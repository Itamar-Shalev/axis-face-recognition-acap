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
