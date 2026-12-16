'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const test = require('node:test');
const vm = require('node:vm');

// Run the shipped status/settings logic. Substitute only the DOM and API.
const source = fs.readFileSync(path.join(__dirname, '../app/html/app.js'), 'utf8');
const html = fs.readFileSync(path.join(__dirname, '../app/html/index.html'), 'utf8');
function section(name) {
  const begin = source.indexOf('// BEGIN ' + name);
  const end = source.indexOf('// END ' + name);
  assert.ok(begin >= 0 && end > begin, name + ' markers');
  return source.slice(begin, end);
}

function harness() {
  const elements = new Map(), requests = [], errors = [];
  class Element {
    constructor(tag = 'div') { this.tagName = tag; this.value = ''; this.textContent = ''; this.children = []; this.dataset = {}; this.disabled = false; this.hidden = false; this.checked = false; this.events = new Map(); this.classList = {add() {}}; }
    set id(value) { this.elementId = value; elements.set(value, this); }
    get id() { return this.elementId; }
    append(...children) { this.children.push(...children); }
    addEventListener(name, callback) { this.events.set(name, callback); }
    reportValidity() { return true; }
    setAttribute() {}
    removeAttribute() {}
    closest() { return $('settings-form'); }
    querySelectorAll() { return [...elements.values()].filter((el) => el.id.startsWith('setting-')); }
  }
  const $ = (id) => { if (!elements.has(id)) { const el = new Element(); el.id = id; } return elements.get(id); };
  const state = {savedSettings: {}, connected: true, settingsDirty: false, renderKeys: {}};
  const context = vm.createContext({
    $, state, Number, String,
    node(tag, className, text) { const el = new Element(tag); el.className = className || ''; el.textContent = text ?? ''; return el; },
    setError(id, message) { $(id).textContent = message; if (message) errors.push(message); }, syncButtons() {}, requestRefresh() {}, toast() {},
    async api(op, payload) { requests.push({op, payload: JSON.parse(JSON.stringify(payload))}); return {ok: true}; },
  });
  // Exercise the real form lock. It disables every input while the save runs.
  vm.runInContext(source.slice(source.indexOf('  async function busy('), source.indexOf('  function emptyState(')), context);
  const definitionStart = source.indexOf('const fieldDefinitions =');
  const definitionEnd = source.indexOf('\n  ];', definitionStart) + '\n  ];'.length;
  vm.runInContext(source.slice(definitionStart, definitionEnd) + '\n' + section('ACCELERATION STATUS') + '\n' + section('SETTINGS CONTROLS') + '\nglobalThis.gui = {accelerationPresentation,renderAcceleration,readSettingValue,buildSettings,fillSettings,saveSettings,updateBackendHint,fieldDefinitions};', context);
  context.gui.buildSettings();
  const settings = {};
  for (const [, key, , type, min] of context.gui.fieldDefinitions) settings[key] = key === 'detector_backend' ? 'auto' : key === 'detector_width' ? 640 : type === 'number' ? min : type === 'checkbox' ? false : '';
  context.gui.fillSettings(settings);
  return {gui: context.gui, $, state, requests, errors, settings};
}

const ready = (overrides = {}) => ({requested_backend: 'auto', state: 'ready', detector_backend: 'a9-dlpu-tflite', recognition_backend: 'opencv-cpu', model_name: 'YuNet 640 × 384', model_sha256: 'a'.repeat(64), load_ms: 11250, inference_ms: 9.25, available: true, ...overrides});

test('DLPU active requires the exact hardware backend and a ready result', () => {
  const {gui} = harness();
  assert.equal(gui.accelerationPresentation(ready()).dlpuActive, true);
  for (const record of [ready({detector_backend: 'opencv-cpu'}), ready({detector_backend: 'armnn-cpu-tflite'}), ready({state: 'loading'}), ready({state: 'failed'}), {requested_backend: 'dlpu'}, {state: 'ready'}, {}]) {
    const view = gui.accelerationPresentation(record);
    assert.equal(view.dlpuActive, false, JSON.stringify(record));
    assert.notEqual(view.badge, 'DLPU active');
    assert.equal(view.job, 'Not measured', 'Stale DLPU latency cannot imply an active accelerator');
  }
});

test('loading, CPU fallback and required-backend failure explain actual behavior', () => {
  const {gui} = harness();
  const loading = gui.accelerationPresentation(ready({state: 'loading', detector_backend: 'opencv-cpu'}));
  assert.equal(loading.badge, 'Preparing DLPU');
  assert.match(loading.notice, /CPU detection continues/);
  assert.match(loading.notice, /first load can take several minutes/);
  const fallback = gui.accelerationPresentation(ready({state: 'fallback', detector_backend: 'opencv-cpu', available: false, error: 'No valid contract.'}));
  assert.equal(fallback.badge, 'CPU fallback');
  assert.match(fallback.notice, /No calibrated DLPU detector is installed/);
  assert.match(fallback.notice, /No valid contract/);
  const required = gui.accelerationPresentation(ready({state: 'failed', requested_backend: 'dlpu', detector_backend: 'none'}));
  assert.equal(required.detector, 'Not running');
  assert.match(required.notice, /analysis is paused/);
  assert.match(required.notice, /Select Auto or CPU/);
  assert.match(required.notice, /video remains independent/);
});

test('status renders detection and recognition independently with measured timings', () => {
  const h = harness();
  h.gui.renderAcceleration(ready({model_calibration: 'representative-images'}));
  assert.equal(h.$('live-detection-backend').textContent, 'ARTPEC-9 DLPU');
  assert.equal(h.$('live-recognition-backend').textContent, 'CPU · SFace');
  assert.equal(h.$('acceleration-job-time').textContent, '9.25 ms');
  assert.equal(h.$('acceleration-load-time').textContent, '11.25 s');
  assert.equal(h.$('acceleration-model-hash').textContent, 'SHA-256 ' + 'a'.repeat(64));
  assert.equal(h.$('acceleration-notice').hidden, true);
  h.gui.renderAcceleration(ready({state: 'fallback', detector_backend: 'opencv-cpu', error: 'Device job failed.'}));
  assert.equal(h.$('live-acceleration-badge').textContent, 'CPU fallback');
  assert.equal(h.$('acceleration-job-time').textContent, 'Not measured');
  assert.equal(h.$('acceleration-notice').hidden, false);
});

test('untrusted status is bounded text, malformed hashes and nonfinite timing are omitted', () => {
  const h = harness();
  const text = '<img src=x onerror=alert(1)>';
  h.gui.renderAcceleration(ready({model_name: text, error: text, model_sha256: text, load_ms: NaN, inference_ms: Infinity}));
  assert.equal(h.$('acceleration-model').textContent, text);
  assert.equal(h.$('acceleration-notice').textContent, text);
  assert.equal(h.$('acceleration-model').children.length, 0);
  assert.equal(h.$('acceleration-model-hash').hidden, true);
  assert.equal(h.$('acceleration-job-time').textContent, 'Not measured');
  assert.equal(h.$('acceleration-load-time').textContent, 'Not measured');
  assert.equal(h.gui.accelerationPresentation(ready({error: 'x'.repeat(5000)})).notice.length, 1500);
});

test('processor choices serialize as strings while CPU input remains numeric', async () => {
  const h = harness();
  assert.deepEqual(h.$('setting-detector_backend').children.map((o) => o.value), ['auto', 'cpu', 'dlpu']);
  h.$('setting-detector_backend').value = 'dlpu';
  h.$('setting-detector_width').value = '480';
  h.gui.updateBackendHint();
  assert.equal(h.$('acceleration-choice-help').hidden, false);
  await h.gui.saveSettings({preventDefault() {}});
  assert.deepEqual(h.errors, []);
  assert.equal(h.requests.length, 1);
  assert.deepEqual(h.requests[0], {op: 'settings', payload: {detector_backend: 'dlpu', detector_width: 480}});
  h.$('setting-detector_backend').value = 'auto'; h.gui.updateBackendHint();
  assert.equal(h.$('acceleration-choice-help').hidden, true);
});

test('invalid processor values fail before any write and legacy APIs receive no new setting', async () => {
  const h = harness();
  h.$('setting-detector_backend').value = 'arbitrary';
  await h.gui.saveSettings({preventDefault() {}});
  assert.equal(h.requests.length, 0);
  assert.match(h.errors[0], /supported face detection processor/);
  const legacy = {...h.settings}; delete legacy.detector_backend;
  h.gui.fillSettings(legacy);
  assert.equal(h.$('setting-detector_backend').disabled, true);
  h.$('setting-analysis_fps').value = '12';
  await h.gui.saveSettings({preventDefault() {}});
  assert.deepEqual(h.requests[0].payload, {analysis_fps: 12});
});

test('all processor status targets are present in the page and obsolete CPU-only claim is removed', () => {
  for (const id of ['live-detection-backend', 'live-recognition-backend', 'live-acceleration-badge', 'live-acceleration-notice', 'detection-backend', 'recognition-backend', 'acceleration-badge', 'acceleration-notice', 'acceleration-model', 'acceleration-model-hash', 'acceleration-calibration', 'acceleration-load-time', 'acceleration-job-time', 'acceleration-choice-help']) assert.ok(html.includes('id="' + id + '"'), id);
  assert.doesNotMatch(html, /This build runs face models on the CPU/);
  assert.match(html, /Identity comparison uses SFace on the CPU/);
});

test('4K and adaptive profile values are saved as strings with typed numeric and privacy controls', async () => {
  const h = harness();
  h.$('setting-capture_resolution').value = '3840x2160';
  h.$('setting-performance_profile').value = 'quality';
  h.$('setting-lighting_mode').value = 'ir';
  h.$('setting-min_quality_score').value = '77';
  h.$('setting-analysis_fps').value = '30';
  h.$('setting-save_captures').checked = true;
  await h.gui.saveSettings({preventDefault() {}});
  assert.deepEqual(h.errors, []);
  assert.deepEqual(h.requests[0].payload, {
    capture_resolution: '3840x2160', performance_profile: 'quality', lighting_mode: 'ir',
    min_quality_score: 77, analysis_fps: 30, save_captures: true,
  });
});

test('form lock preserves focus 0 as an intentional choice and skips unsupported focus controls', async () => {
  const h = harness();
  const input = h.$('setting-capture_min_focus');
  assert.deepEqual([input.min, input.max, input.step].map(Number), [0, 100, 1]);
  h.gui.fillSettings({...h.settings, capture_min_focus: 55});
  input.value = '0';
  h.$('setting-min_quality_score').value = '68';
  await h.gui.saveSettings({preventDefault() {}});
  assert.deepEqual(h.requests[0].payload, {capture_min_focus: 0, min_quality_score: 68});
  assert.equal(input.disabled, false);
  const legacy = {...h.settings};
  delete legacy.capture_min_focus;
  h.gui.fillSettings(legacy);
  input.value = '90';
  h.$('setting-analysis_fps').value = '15';
  await h.gui.saveSettings({preventDefault() {}});
  assert.deepEqual(h.requests[1].payload, {analysis_fps: 15});
  assert.equal(input.disabled, true);
});
