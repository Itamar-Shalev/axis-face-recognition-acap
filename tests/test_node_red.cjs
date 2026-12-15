// SPDX-License-Identifier: MIT
// Execute the importable Function node with Node-RED's message/context API.
'use strict';
const assert = require('node:assert/strict');
const flow = require('../docs/face-lab.json');
const fn = flow.find(node => node.type === 'function');
assert.equal(fn.outputs, 5);
for (const node of flow) {
  for (const id of (node.wires || []).flat()) assert.ok(flow.some(other => other.id === id));
}
const run = new Function('msg', 'context', 'env', fn.func);
const context = new Map();
const token = 'test-receiver-secret-000000000';
const env = new Map([['FACE_LAB_TOKEN', token]]);
const payload = {
  event_id: 'abc123', timestamp: '2026-12-16T11:00:00Z', known: true,
  application: 'face_recognition', schema_version: 1, type: 'recognized',
  similarity: .65, detection_score: .9, face_count: 1, quality: 92, group_ids: ['g1'],
  person_id: 'p1', person_name: 'Example', zone_id: 'Door',
};
const request = (event = payload, auth = token) => ({
  req: {headers: {authorization: 'Bearer ' + auth, 'idempotency-key': event.event_id}},
  res: {}, payload: {...event, malicious: 'unexpected'},
});
const mqtt = (event, retain = false) => ({
  payload: JSON.stringify({
    topic: 'axis:CameraApplicationPlatform/FaceRecognitionLab/Recognition',
    message: {data: {...event, known: event.known ? '1' : '0', group_ids: JSON.stringify(event.group_ids),
      quality: String(event.quality), similarity: String(event.similarity)}},
  }), retain,
});
assert.equal(run(request(), context, new Map())[0].statusCode, 503);
assert.equal(run(request(payload, 'wrong'), context, env)[0].statusCode, 401);
assert.equal(run(request({...payload, quality: -1}), context, env)[0].statusCode, 400);
const headers = request();
headers.req.headers['idempotency-key'] = 'invalid';
assert.equal(run(headers, context, env)[0].statusCode, 400);
let received = run(request(), context, env);
assert.equal(received[0].statusCode, 202);
assert.deepEqual(received[1].payload.group_ids, ['g1']);
assert.equal(received[1].payload.zone_id, 'Door');
assert(!JSON.stringify(received.slice(1)).includes(token));
assert(!JSON.stringify(received.slice(1)).includes('malicious'));
assert.equal(run(request(), context, env)[0].statusCode, 200);
assert(!run(mqtt(payload), context, env).some(Boolean));
const second = {...payload, event_id: 'xyz'};
assert.equal(run(mqtt(second, true), context, env), null);
received = run(mqtt(second), context, env);
assert(!received[0]);
assert.deepEqual(received[1].payload.group_ids, ['g1']);
assert.equal(received[1].payload.quality, 92);
assert.equal(received[1].source, 'mqtt');
for (const [type, index] of [['unknown', 2], ['count', 3], ['fault', 3], ['recovered', 3], ['test', 4]]) {
  received = run(request({...payload, event_id: type, type, known: false}), context, env);
  assert.equal(received[index].payload.type, type);
  assert.equal(received[index].payload.person_id, '');
  assert.deepEqual(received[index].payload.group_ids, []);
}
console.log('Node-RED HTTP and MQTT Function tests passed.');
