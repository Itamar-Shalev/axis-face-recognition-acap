'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const test = require('node:test');
const vm = require('node:vm');

// Run the shipped transport, with camera/browser boundaries substituted. No
// browser packages or network are needed to exercise parsing and cancellation.
const source = fs.readFileSync(path.join(__dirname, '../app/html/app.js'), 'utf8');
const begin = source.indexOf('// BEGIN PREVIEW TRANSPORT');
const end = source.indexOf('// END PREVIEW TRANSPORT');
assert.ok(begin >= 0 && end > begin);

function harness(fetchImpl = () => new Promise(() => {})) {
  let clock = 100000, nextId = 0;
  const intervals = new Map(), timers = new Map(), frames = new Map(), urls = new Set(), updates = [], requests = [];
  class TestURL extends URL {
    static createObjectURL() { const id = 'blob:test-' + ++nextId; urls.add(id); return id; }
    static revokeObjectURL(id) { urls.delete(id); }
  }
  const context = vm.createContext({
    Uint8Array, TextEncoder, TextDecoder, Blob, AbortController, URL: TestURL,
    Date: class extends Date { static now() { return clock; } },
    location: {origin: 'https://192.0.2.23'},
    setInterval(fn) { const id = ++nextId; intervals.set(id, fn); return id; },
    clearInterval(id) { intervals.delete(id); },
    setTimeout(fn) { const id = ++nextId; timers.set(id, fn); return id; },
    clearTimeout(id) { timers.delete(id); },
    Image: class { async decode() {} },
    fetch(url, options) { requests.push([String(url), options]); return fetchImpl(url, options); },
  });
  vm.runInContext(source.slice(begin, end) + '\nglobalThis.exports = {MjpegParser, CameraPreview};', context);
  const video = {
    hidden: true, readyState: 0, videoWidth: 0, currentTime: 0,
    buffered: {length: 0}, playCalls: 0, pauseCalls: 0,
    play() { this.playCalls += 1; return Promise.resolve(); },
    pause() { this.pauseCalls += 1; }, load() {},
    removeAttribute(name) { delete this[name]; },
    requestVideoFrameCallback(fn) { const id = ++nextId; frames.set(id, fn); return id; },
    cancelVideoFrameCallback(id) { frames.delete(id); },
  };
  const image = {hidden: true, removeAttribute(name) { delete this[name]; }};
  const preview = new context.exports.CameraPreview(video, image, (...args) => updates.push(args));
  return {
    ...context.exports, preview, video, image, updates, requests, urls, intervals, timers, frames,
    tick(ms = 1000) { clock += ms; for (const fn of [...intervals.values()]) fn(); },
    frame() { const [id, callback] = frames.entries().next().value; frames.delete(id); video.readyState = 4; video.videoWidth = 1280; callback(); },
  };
}

const jpeg = Uint8Array.from([0xff, 0xd8, 1, 2, 3, 0xff, 0xd9]);
function multipart(images, closing = true) {
  const parts = [];
  for (const frame of images) parts.push(Buffer.from('--cam\r\nContent-Type: image/jpeg\r\nContent-Length: ' + frame.length + '\r\n\r\n'), Buffer.from(frame), Buffer.from('\r\n'));
  if (closing) parts.push(Buffer.from('--cam--\r\n'));
  return Buffer.concat(parts);
}

test('MJPEG parses headers and JPEG bodies split at every byte boundary', () => {
  const {MjpegParser} = harness();
  const frames = [];
  const parser = new MjpegParser('multipart/x-mixed-replace; boundary="cam"', (frame) => frames.push(frame));
  for (const byte of multipart([jpeg, jpeg, jpeg])) parser.push(Uint8Array.of(byte));
  assert.equal(frames.length, 3);
  assert.deepEqual(frames[0], jpeg);
  assert.equal(parser.ended, true);
});

test('MJPEG uses declared lengths even when JPEG bytes contain a multipart-like sequence', () => {
  const {MjpegParser} = harness();
  const tricky = Buffer.concat([Buffer.from([0xff, 0xd8]), Buffer.from('--cam\r\nContent-Length: 2'), Buffer.from([0xff, 0xd9])]);
  const frames = [];
  const parser = new MjpegParser('multipart/x-mixed-replace; boundary=cam', (frame) => frames.push(frame));
  parser.push(multipart([tricky, jpeg]));
  assert.equal(frames.length, 2);
  assert.deepEqual(Buffer.from(frames[0]), tricky);
});

test('MJPEG bounds invalid headers, duplicate lengths, oversized frames, and malformed images', () => {
  const {MjpegParser} = harness();
  assert.throws(() => new MjpegParser('text/html', () => {}), /MJPEG stream/);
  for (const headers of [
    'Content-Type: image/jpeg\r\nContent-Length: 3000000',
    'Content-Type: image/jpeg\r\nContent-Length: 7\r\nContent-Length: 7',
    'Content-Type: text/html\r\nContent-Length: 7',
    'Content-Type: image/jpeg',
  ]) {
    const parser = new MjpegParser('multipart/x-mixed-replace; boundary=cam', () => assert.fail('No invalid frame may escape'));
    assert.throws(() => parser.push(Buffer.from('--cam\r\n' + headers + '\r\n\r\n')), /headers/);
  }
  const parser = new MjpegParser('multipart/x-mixed-replace; boundary=cam', () => assert.fail('No invalid frame may escape'));
  assert.throws(() => parser.push(multipart([Buffer.from('notjpeg')])), /invalid preview image/);
  const oversized = new MjpegParser('multipart/x-mixed-replace; boundary=cam', () => {});
  assert.throws(() => oversized.push(new Uint8Array(4 * 1024 * 1024 + 1)), /preview limit/);
});

test('H264 uses same-origin camera video; LIVE requires an observed displayed frame', () => {
  const h = harness();
  h.preview.start('auto', '1280x720');
  const url = new URL(h.video.src);
  assert.equal(url.origin, 'https://192.0.2.23');
  assert.equal(url.pathname, '/axis-cgi/media.cgi');
  assert.equal(url.searchParams.get('videocodec'), 'h264');
  assert.equal(url.searchParams.get('container'), 'mp4');
  assert.equal(url.searchParams.get('fps'), '25');
  assert.equal(url.searchParams.get('audio'), '0');
  assert.equal(h.updates.at(-1)[0], 'connecting');
  assert.equal(h.video.hidden, true);
  h.preview.start('auto', '1280x720');
  assert.equal(h.video.playCalls, 1, 'A status refresh must not open a second camera stream');
  h.video.readyState = 2; h.video.videoWidth = 1280; h.video.onloadeddata();
  assert.equal(h.video.hidden, false, 'Decoded video must be compositable to receive video frame callbacks');
  assert.equal(h.updates.at(-1)[0], 'connecting', 'Loading data alone does not confirm a displayed frame');
  h.frame();
  assert.equal(h.video.hidden, false);
  assert.equal(h.updates.at(-1)[0], 'live');
  for (let i = 0; i < 24; i += 1) h.frame();
  h.tick();
  assert.match(h.updates.at(-1)[1], /25\.0 FPS displayed/);
  assert.equal(h.updates.at(-1)[3], 25);
  h.preview.stop();
  assert.equal(h.preview.active, false);
  assert.equal(h.video.src, undefined);
  assert.equal(h.intervals.size, 0);
});

test('H264 startup timeout falls back to authenticated MJPEG; stop aborts its request', () => {
  const h = harness();
  h.preview.start('auto', '1920x1080');
  h.tick(11000);
  assert.equal(h.requests.length, 1);
  const [rawUrl, request] = h.requests[0];
  const url = new URL(rawUrl);
  assert.equal(url.pathname, '/axis-cgi/mjpg/video.cgi');
  assert.equal(url.searchParams.get('resolution'), '1920x1080');
  assert.equal(request.credentials, 'same-origin');
  assert.match(h.updates.at(-1)[1], /MJPEG fallback/);
  assert.equal(h.updates.at(-1)[0], 'connecting');
  h.preview.stop();
  assert.equal(request.signal.aborted, true);
  assert.equal(h.intervals.size, 0);
  assert.equal(h.timers.size, 0);
});

test('browsers without video frame callbacks never label the requested FPS as measured', () => {
  const h = harness();
  delete h.video.requestVideoFrameCallback;
  h.preview.start('auto', '1280x720');
  h.video.readyState = 4; h.video.videoWidth = 1280;
  h.video.onloadeddata(); h.video.currentTime = 1; h.tick();
  assert.equal(h.updates.at(-1)[0], 'live');
  assert.match(h.updates.at(-1)[1], /25 FPS requested/);
  assert.match(h.updates.at(-1)[1], /displayed FPS unavailable/);
  assert.equal(h.updates.at(-1)[3], null);
  assert.doesNotMatch(h.updates.at(-1)[1], /25(?:\.0)? FPS displayed/);
  h.preview.stop();
});

test('MJPEG startup stall retries with one connection and pause cancels the scheduled retry', () => {
  const h = harness();
  h.preview.start('mjpeg', '1280x720');
  const request = h.requests[0][1];
  h.tick(11000);
  assert.equal(request.signal.aborted, true);
  assert.equal(h.updates.at(-1)[0], 'offline');
  assert.equal(h.timers.size, 1);
  h.preview.stop();
  assert.equal(h.timers.size, 0);
  assert.equal(h.requests.length, 1);
});

test('MJPEG renders newest decoded image, reports live only then, and releases image URLs', async () => {
  const h = harness(async () => ({ok: true, headers: {get: () => 'multipart/x-mixed-replace; boundary=cam'}, body: {getReader() {
    let first = true;
    return {read: () => first ? (first = false, Promise.resolve({done: false, value: multipart([jpeg, jpeg], false)})) : new Promise(() => {}), async cancel() {}};
  }}}));
  h.preview.start('mjpeg', '1280x720');
  assert.equal(h.image.hidden, true);
  await new Promise(setImmediate);
  assert.equal(h.image.hidden, false, JSON.stringify(h.updates));
  assert.equal(h.updates.at(-1)[0], 'live');
  assert.equal(h.urls.size, 1, 'Only the displayed image URL is retained');
  h.preview.stop();
  assert.equal(h.urls.size, 0);
  assert.equal(h.image.hidden, true);
});

test('changing quality releases old media and constrains untrusted source selections', () => {
  const h = harness();
  h.preview.start('auto', '1280x720'); h.frame();
  h.preview.start('auto', '1920x1080');
  assert.equal(h.updates.at(-1)[0], 'connecting');
  assert.equal(h.video.hidden, true);
  assert.equal(new URL(h.video.src).searchParams.get('resolution'), '1920x1080');
  h.preview.start('https://elsewhere.invalid', 'https://elsewhere.invalid');
  assert.equal(new URL(h.video.src).origin, 'https://192.0.2.23');
  assert.equal(new URL(h.video.src).searchParams.get('resolution'), '1280x720');
  h.preview.stop();
});

test('late load, frame, and error callbacks cannot revive a released video connection', () => {
  const h = harness();
  h.preview.start('auto', '1280x720');
  const oldLoad = h.video.onloadeddata, oldError = h.video.onerror, oldFrame = [...h.frames.values()][0];
  h.preview.stop();
  h.preview.start('auto', '1920x1080');
  h.video.readyState = 4; h.video.videoWidth = 1920;
  const updateCount = h.updates.length;
  oldLoad(); oldFrame(); oldError();
  assert.equal(h.updates.length, updateCount);
  assert.equal(h.video.hidden, true);
  assert.equal(h.preview.transport, 'h264');
  assert.equal(h.requests.length, 0, 'A stale error cannot start an MJPEG fallback');
  h.video.onloadeddata(); h.frame();
  assert.equal(h.updates.at(-1)[0], 'live');
  h.preview.stop();
});

const liveSource = fs.readFileSync(path.join(__dirname, '../app/html/live.js'), 'utf8');
const liveBegin = liveSource.indexOf('// BEGIN LIVE HELPERS');
const liveEnd = liveSource.indexOf('// END LIVE HELPERS');
assert.ok(liveBegin >= 0 && liveEnd > liveBegin);
const helpers = vm.createContext({});
vm.runInContext(liveSource.slice(liveBegin, liveEnd) + '\nglobalThis.exports = {readResolutions, planVideo, drawnZone};', helpers);
const {readResolutions, planVideo, drawnZone} = helpers.exports;

test('VAPIX channel and codec-specific lists override generic sizes, deduplicate, sort, and reject unexpected values', () => {
  const caps = readResolutions([
    'root.Properties.Image.Resolutions=4096x2160,1280x720',
    'root.Properties.Image.I0.Resolution=1280x720,2592x1944',
    'Properties.Image.I1.H264.Resolution=2560x1440',
    'Properties.Image.I0.H264.Resolution=1280x720, 3840x2160,1920X1080,1280x720,9999x9999,0x1080,240x100&camera=2',
    'root.Properties.Image.I0.JPEG.Resolution=1280x720,1920x1080'
  ].join('\r\n'));
  assert.deepEqual([...caps.h264], ['3840x2160', '1920x1080', '1280x720']);
  assert.deepEqual([...caps.jpeg], ['1920x1080', '1280x720']);
  assert.equal(planVideo('auto', 'auto', caps).resolution, '3840x2160');
  assert.equal(planVideo('mjpeg', 'auto', caps).resolution, '1920x1080');
});

test('1080p cameras are never offered a verified 4K target from a different channel', () => {
  const caps = readResolutions('root.Properties.Image.I1.Resolution=3840x2160\nProperties.Image.Resolutions=1280x720,1920x1080');
  assert.deepEqual([...caps.h264], ['1920x1080', '1280x720']);
  assert.deepEqual([...caps.jpeg], [...caps.h264]);
  assert.equal(planVideo('auto', 'auto', caps).resolution, '1920x1080');
  assert.equal(readResolutions('<html>Login</html>').h264.length, 0);
});

test('4K targets are sent to native media.cgi, decoded size is reported independently, and Max FPS maps to zero', () => {
  const h = harness();
  h.preview.start('auto', '3840x2160', '0');
  const url = new URL(h.video.src);
  assert.equal(url.searchParams.get('resolution'), '3840x2160');
  assert.equal(url.searchParams.get('fps'), '0');
  assert.doesNotMatch(h.updates.at(-1)[1], /received/);
  h.video.videoHeight = 720;
  h.frame();
  assert.match(h.updates.at(-1)[1], /requested 3840 × 2160/);
  assert.match(h.updates.at(-1)[1], /received 1280 × 720/);
  assert.doesNotMatch(h.updates.at(-1)[1], /4K UHD/);
  h.preview.stop();
});

test('only automatic quality can step down when a 4K H264 stream has no matching JPEG mode', () => {
  const caps = readResolutions('Properties.Image.I0.H264.Resolution=3840x2160,1920x1080,1280x720\nProperties.Image.I0.JPEG.Resolution=1920x1080,1280x720');
  const h = harness();
  const exact = planVideo('auto', '3840x2160', caps);
  h.preview.start('auto', exact.resolution, '30', exact.alternatives);
  h.video.onerror();
  assert.equal(h.updates.at(-1)[0], 'offline');
  assert.equal(h.requests.length, 0);
  const auto = planVideo('auto', 'auto', caps);
  h.preview.start('auto', auto.resolution, '30', auto.alternatives);
  h.video.onerror();
  assert.equal(new URL(h.video.src).searchParams.get('resolution'), '1920x1080');
  assert.match(h.updates.at(-1)[1], /fallback 1920 × 1080/);
  h.video.onerror();
  assert.equal(new URL(h.requests[0][0]).searchParams.get('resolution'), '1920x1080');
  assert.equal(new URL(h.requests[0][0]).searchParams.get('fps'), '30');
  h.preview.stop();
});

test('4K MJPEG permits split high-resolution images with a separate 8 MiB bound', () => {
  const {MjpegParser} = harness();
  const output = [];
  const parser = new MjpegParser('multipart/x-mixed-replace; boundary=cam', (frame) => output.push(frame), true);
  const large = Buffer.alloc(3 * 1024 * 1024);
  large.set([255, 216]); large.set([255, 217], large.length - 2);
  const input = multipart([large]);
  for (let i = 0; i < input.length; i += 512) parser.push(input.subarray(i, i + 512));
  assert.equal(output.length, 1);
  assert.deepEqual(Buffer.from(output[0]), large);
  const invalid = new MjpegParser('multipart/x-mixed-replace; boundary=cam', () => {}, true);
  assert.throws(() => invalid.push(Buffer.from('--cam\r\nContent-Type: image/jpeg\r\nContent-Length: 8388609\r\n\r\n')), /headers/);
});

test('drawing in reverse or outside the image yields normalized, bounded regions', () => {
  assert.deepEqual({...drawnZone({x: 0.92, y: 0.8}, {x: 0.2, y: 0.1})}, {x: 0.2, y: 0.1, w: 0.72, h: 0.7});
  assert.deepEqual({...drawnZone({x: 0.5, y: 0.5}, {x: 1.2, y: -0.2})}, {x: 0.5, y: 0, w: 0.5, h: 0.5});
});

// Run the on-demand synchronized JPEG path independently of camera video.
function analysisHarness() {
  const requests = [], rendered = [], polls = [], dom = {}, responses = [];
  const $ = id => dom[id] ??= {hidden:false, style:{}, replaceChildren() { this.cleared = true; }};
  const state = {view:'live', connected:true, frameGeneration:0, frameLoading:false, lastReceived:Date.now()};
  const document = {hidden:false, documentElement:{classList:{contains:() => !!state.private}}};
  const context = vm.createContext({
    $, state, document, AbortController, clearTimeout, setTimeout, URL,
    isAnalysisView:() => !state.native, time:t => t, previewText:en => en, previewSize:s => s,
    apiUrl:(op, {seq}) => seq, schedulePoll:delay => polls.push(delay),
    Image:class { async decode() { this.naturalWidth = 1280; this.naturalHeight = 720; } },
    renderOverlays:faces => rendered.push(faces),
    async fetch(seq) {
      requests.push(seq);
      const status = await (responses.shift() ?? 200);
      return {status, ok:status === 200, blob:async () => new Blob([jpeg])};
    }
  });
  const cancel = source.slice(source.indexOf('  function cancelAnalysisFrame('), source.indexOf('  function syncPreview('));
  const frames = source.slice(source.indexOf('// BEGIN ANALYSIS PREVIEW'), source.indexOf('// END ANALYSIS PREVIEW'));
  vm.runInContext(cancel + frames + '\nglobalThis.gui = {requestFrame, cancelAnalysisFrame};', context);
  const snapshot = (preview = null) => ({faces:['current'], status:{running:true, frame_seq:81, frame_age_seconds:.05, preview}});
  const request = async (sample) => {
    context.gui.requestFrame(sample);
    await new Promise(resolve => setImmediate(resolve));
  };
  return {requests, rendered, polls, responses, $, state, document, request, snapshot, cancel:context.gui.cancelAnalysisFrame};
}

test('cold preview arms quietly, then renders matching JPEG labels and renews a stalled lease', async () => {
  const h = analysisHarness();
  h.responses.push(404, 404);
  await h.request(h.snapshot());
  await h.request(h.snapshot());
  assert.deepEqual(h.requests, [81, 81]);
  assert.deepEqual(h.polls, [250]);
  assert.equal(h.rendered.length, 0);
  assert.notEqual(h.$('stream-status').textContent, 'RETRYING');
  const preview = {frame_seq:79, frame_age_seconds:.25, frame_at:'12:43', faces:['matched']};
  await h.request(h.snapshot(preview));
  await h.request(h.snapshot(preview));
  assert.deepEqual(h.requests, [81, 81, 79, 79]);
  assert.deepEqual(h.rendered, [['matched']]);
  assert.equal(h.state.displayedSeq, 79);
  assert.equal(h.$('frame-timestamp').textContent, 'Frame 12:43');
  assert.match(h.$('preview-detail').textContent, /1280x720/);
  h.responses.push(404);
  await h.request(h.snapshot({...preview, frame_age_seconds:6}));
  assert.equal(h.requests.at(-1), 81);
  assert.equal(h.state.frameUrl, null);
  assert.equal(h.$('live-image').hidden, true);
  assert.equal(h.$('face-overlays').cleared, true);
  assert.equal(h.$('live-face-list').cleared, true);
});

test('native, paused, private and hidden views keep the synchronized preview encoder idle', async () => {
  const h = analysisHarness();
  const sample = h.snapshot({frame_seq:79, frame_age_seconds:.25, frame_at:'12:43', faces:['matched']});
  for (const [obj, key] of [[h.state, 'native'], [h.state, 'private'], [h.document, 'hidden'], [h.$('pause-preview'), 'checked']]) {
    obj[key] = true;
    await h.request(sample);
    obj[key] = false;
  }
  h.state.view = 'diagnostics';
  await h.request(sample);
  assert.equal(h.requests.length, 0);
  h.state.view = 'live';
  let resolve;
  h.responses.push(new Promise(done => { resolve = done; }));
  await h.request(sample);
  h.cancel();
  resolve(200);
  await new Promise(done => setImmediate(done));
  assert.equal(h.rendered.length, 0);
  assert.equal(h.state.frameLoading, false);
});
