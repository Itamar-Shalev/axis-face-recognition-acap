'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const test = require('node:test');
const vm = require('node:vm');

const source = fs.readFileSync(path.join(__dirname, '../app/html/dashboard.js'), 'utf8');
const begin = source.indexOf('// BEGIN DIAGNOSTIC METRICS');
const end = source.indexOf('// END DIAGNOSTIC METRICS');
assert.ok(begin >= 0 && end > begin);
const context = vm.createContext({});
vm.runInContext(source.slice(begin, end) + '\nglobalThis.diagnostics = {sampleOf, summary, chartPath, benchmarkReport};', context);
const {sampleOf, summary, chartPath, benchmarkReport} = context.diagnostics;
function snapshot(sequence, uptime, time = 74) {
  return {
    camera: {width:3840, height:2160},
    people:[{name:'PRIVATE_NAME'}],
    settings:{performance_profile:'balanced', webhook_url:'PRIVATE_URL'},
    status:{
      running:true, frame_age_seconds:.3, fps:8.1, uptime_s:uptime, frame_seq:sequence,
      acceleration:{state:'ready', detector_backend:'a9-dlpu-tflite', inference_ms:11.2},
      performance:{total_ms:time, recognition_ms:22, skipped_capture_frames:3},
      process_cpu_percent:189, process_rss_bytes:7456
    }
  };
}

test('benchmark uses camera time and processed frames and excludes repeated frames', () => {
  const observations = [[12, 5, 70], [16, 6, 75], [16, 7, 75], [42, 8, 86]];
  const report = benchmarkReport(observations.map(([id, time, ms]) => sampleOf(snapshot(id, time, ms), 900)));
  assert.equal(report.source, '3840 × 2160');
  assert.equal(report.processed_frames, 30);
  assert.equal(report.duration_seconds, 3);
  assert.equal(report.analysis_fps, 10);
  assert.equal(report.sampled_frame_ms.samples, 2);
  assert.equal(report.sampled_frame_ms.median, 80.5);
  assert.equal(report.sampled_frame_ms.p95, 86);
  assert.equal(report.detection_ms, null);
  assert.equal(report.skipped_frames, 0);
  assert.equal(report.process_cpu_percent.mean, 189);
  assert.doesNotMatch(JSON.stringify(report), /PRIVATE/);
});

test('stale or paused analysis never reports fresh device metrics', () => {
  const data = snapshot(3, 4);
  data.status.frame_age_seconds = 5;
  for (const field of ['latency','fps','dlpu']) assert.equal(sampleOf(data, 0)[field], null);
  data.status.frame_age_seconds = 0;
  data.status.performance.motion_paused = true;
  assert.equal(sampleOf(data, 0).valid, false);
  data.status.performance.motion_paused = false;
  data.status.acceleration.state = 'loading';
  assert.equal(sampleOf(data, 0).backend, null);
  assert.equal(sampleOf(data, 0).dlpu, null);
  data.status.acceleration = {state:'ready', detector_backend:'opencv-cpu', inference_ms:10};
  assert.equal(sampleOf(data, 0).dlpu, null);
});

test('empty timings, resets and invalid frame deltas cannot produce benchmark results', () => {
  const first = sampleOf(snapshot(3, 4), 10);
  const empty = sampleOf(snapshot(4, 5, 0), 20);
  assert.equal(benchmarkReport([first, empty]), null);
  assert.equal(benchmarkReport([first, first]), null);
  assert.equal(benchmarkReport([first, sampleOf(snapshot(1, 1), 30)]), null);
  assert.equal(summary([Infinity, NaN, null, undefined]), null);
});

test('charts omit malformed data and leave gaps across missing samples', () => {
  const values = [1, 2, null, 3, NaN, 5].map((fps, i) => ({fps, now:i * 1000}));
  values.push({fps:6, now:11000});
  const path = chartPath(values, 'fps');
  assert.equal((path.match(/M/g) || []).length, 4);
  assert.equal((path.match(/L/g) || []).length, 1);
  assert.doesNotMatch(path, /NaN|Infinity/);
  assert.equal(chartPath([], 'fps'), '');
});

test('benchmarks separate on-demand encoding, pixel conversion, parallel capture and target frame budget', () => {
  function sample(id, encoded) {
    const data = snapshot(10 * id, id);
    data.status.capture_policy = {focus_rejected:id * 2};
    Object.assign(data.status.performance, {preview_encoded:encoded, preview_ms:encoded ? 17 : 0,
      source_ms:10, capture_copy_ms:4, sparse_nv12:!encoded, target_fps:20});
    return sampleOf(data, id * 1000);
  }
  const first = sample(1, false), last = sample(3, true);
  assert.equal(first.encoding, null);
  const report = benchmarkReport([first, sample(2, false), last, last]);
  assert.equal(report.source_ms.median, 10);
  assert.equal(report.capture_copy_ms.median, 4);
  assert.equal(report.frame_budget_ms.median, 50);
  assert.equal(report.preview_ms.samples, 1);
  assert.equal(report.preview_ms.median, 17);
  assert.equal(report.sparse_nv12_samples, 1);
  assert.equal(report.preview_encoded_samples, 1);
  assert.equal(report.focus_rejected, 4);
  assert.doesNotMatch(JSON.stringify(report), /PRIVATE/);
  const legacy = benchmarkReport([sampleOf(snapshot(1, 1), 1), sampleOf(snapshot(2, 2), 2)]);
  for (const key of ['source_ms','capture_copy_ms','frame_budget_ms','preview_encoded_samples','sparse_nv12_samples','focus_rejected']) {
    assert.equal(legacy[key], null);
  }
});
