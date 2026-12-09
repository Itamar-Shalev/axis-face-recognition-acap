'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const test = require('node:test');
const vm = require('node:vm');

// Execute the API transport shipped in the GUI. Substitute only the browser
// fetch/timer boundaries; do not copy the handshake implementation into tests.
const source = fs.readFileSync(path.join(__dirname, '../app/html/app.js'), 'utf8');
const begin = source.indexOf('// BEGIN API TRANSPORT');
const end = source.indexOf('// END API TRANSPORT');
assert.ok(begin >= 0 && end > begin);
const tokenA = '1234567890abcdef'.repeat(4);
const tokenB = 'fedcba0987654321'.repeat(4);

function response(status, data, malformed = false) {
  return {status, ok: status >= 200 && status < 300, async json() {
    if (malformed) throw new SyntaxError('not JSON');
    return data;
  }};
}

function harness(fetchImpl) {
  const requests = [], timers = new Map(), deadlines = [];
  let nextId = 0;
  const context = vm.createContext({
    URL, AbortController, TypeError,
    location: {href: 'https://10.0.0.23/local/face_recognition/index.html#captures'},
    setTimeout(callback, ms) {
      deadlines.push(ms);
      const id = ++nextId;
      timers.set(id, callback);
      return id;
    },
    clearTimeout(id) { timers.delete(id); },
    fetch(url, options) {
      requests.push({url: String(url), options});
      return fetchImpl(url, options, requests.length);
    },
  });
  vm.runInContext(source.slice(begin, end) + '\nglobalThis.api = api;', context);
  return {
    api: context.api, requests, timers, deadlines,
    expire() { for (const callback of [...timers.values()]) callback(); },
  };
}

function operation(request) { return new URL(request.url).searchParams.get('op'); }

test('enrollment obtains a fresh authenticated session, then makes exactly one protected write', async () => {
  const h = harness(async (_url, _options, number) => number === 1
    ? response(200, {ok: true, csrf_token: tokenA})
    : response(200, {ok: true, person_id: 'person-1'}));
  const payload = {name: 'Test person', capture_ids: ['capture-1']};
  assert.equal((await h.api('enroll', payload)).person_id, 'person-1');
  assert.deepEqual(h.requests.map(operation), ['session', 'enroll']);
  const [session, mutation] = h.requests;
  assert.equal(session.options.method, 'GET');
  assert.equal(session.options.body, undefined);
  assert.equal(session.options.headers['X-FaceLab-CSRF'], undefined);
  assert.equal(mutation.options.method, 'POST');
  assert.equal(mutation.options.headers['Content-Type'], 'application/json');
  assert.equal(mutation.options.headers['X-FaceLab-Request'], '1');
  assert.equal(mutation.options.headers['X-FaceLab-CSRF'], tokenA);
  assert.deepEqual(JSON.parse(mutation.options.body), payload);
  for (const request of h.requests) {
    const url = new URL(request.url);
    assert.equal(url.origin, 'https://10.0.0.23');
    assert.equal(url.pathname, '/local/face_recognition/api.cgi');
    assert.deepEqual([...url.searchParams.keys()], ['op']);
    assert.equal(url.hash, '');
    assert.equal(request.options.credentials, 'same-origin');
    assert.equal(request.options.mode, 'same-origin');
    assert.equal(request.options.redirect, 'error');
    assert.equal(request.options.cache, 'no-store');
    assert.equal(request.options.headers.Accept, 'application/json');
    assert.ok(!request.url.includes(tokenA));
    assert.ok(!String(request.options.body).includes(tokenA));
  }
  assert.equal(session.options.signal, mutation.options.signal, 'Both fetches share one cancellation deadline');
  assert.deepEqual(h.deadlines, [30000]);
  assert.equal(h.timers.size, 0);
});

test('ordinary reads use a single GET without obtaining or sending a write token', async () => {
  const h = harness(async () => response(200, {ok: true, faces: []}));
  await h.api('state');
  assert.deepEqual(h.requests.map(operation), ['state']);
  assert.equal(h.requests[0].options.method, 'GET');
  assert.equal(h.requests[0].options.body, undefined);
  assert.equal(h.requests[0].options.headers['X-FaceLab-CSRF'], undefined);
  assert.deepEqual(h.deadlines, [10000]);
  assert.equal(h.timers.size, 0);
});

test('subsequent changes fetch another session instead of retaining a stale token', async () => {
  const h = harness(async (_url, _options, number) => number % 2
    ? response(200, {ok: true, csrf_token: number === 1 ? tokenA : tokenB})
    : response(200, {ok: true}));
  await h.api('settings', {match_threshold: 0.55});
  await h.api('person_update', {id: 'person-1', name: 'Updated'});
  assert.deepEqual(h.requests.map(operation), ['session', 'settings', 'session', 'person_update']);
  assert.equal(h.requests[1].options.headers['X-FaceLab-CSRF'], tokenA);
  assert.equal(h.requests[3].options.headers['X-FaceLab-CSRF'], tokenB);
  assert.notEqual(h.requests[1].options.signal, h.requests[3].options.signal);
});

test('failed or unsupported session endpoint never submits the change or reflects its body', async () => {
  for (const status of [401, 403, 404, 500, 503]) {
    const h = harness(async () => response(status, {ok: false, message: 'private token ' + tokenA}));
    await assert.rejects(h.api('enroll', {name: 'Test'}), (error) => {
      assert.match(error.message, /Sign in|latest version|application is running/);
      assert.ok(!error.message.includes(tokenA));
      return true;
    });
    assert.deepEqual(h.requests.map(operation), ['session']);
    assert.equal(h.timers.size, 0);
  }
});

test('missing, malformed, or unexpected session responses fail closed before POST', async () => {
  const invalid = [
    null, [], 'wrong', {}, {ok: false, csrf_token: tokenA},
    {ok: true}, {ok: true, csrf_token: 123}, {ok: true, csrf_token: ''},
    {ok: true, csrf_token: tokenA.slice(1)}, {ok: true, csrf_token: tokenA + '0'},
    {ok: true, csrf_token: tokenA.toUpperCase()}, {ok: true, csrf_token: 'g'.repeat(64)},
    {ok: true, csrf_token: tokenA + '\r\nInjected: value'},
  ];
  for (const data of invalid) {
    const h = harness(async () => response(200, data));
    await assert.rejects(h.api('settings', {analysis_fps: 12}), /establish a write session.*Ctrl\+F5/);
    assert.deepEqual(h.requests.map(operation), ['session']);
    assert.equal(h.timers.size, 0);
  }
  const h = harness(async () => response(200, null, true));
  await assert.rejects(h.api('settings', {}), /establish a write session/);
  assert.deepEqual(h.requests.map(operation), ['session']);
});

test('an aborted handshake cannot submit a write even if JSON becomes available afterwards', async () => {
  let resolveSession;
  const h = harness(() => new Promise((resolve) => { resolveSession = resolve; }));
  const change = h.api('enroll', {name: 'Test'});
  h.expire();
  assert.equal(h.requests[0].options.signal.aborted, true);
  resolveSession(response(200, {ok: true, csrf_token: tokenA}));
  await assert.rejects(change, /did not respond in time/);
  assert.deepEqual(h.requests.map(operation), ['session']);
  assert.equal(h.timers.size, 0);
});

test('a rotated or rejected write token produces refresh guidance without automatic replay', async () => {
  const h = harness(async (_url, _options, number) => number === 1
    ? response(200, {ok: true, csrf_token: tokenA})
    : response(403, {ok: false, error: 'write_session_required', message: 'private token ' + tokenA}));
  await assert.rejects(h.api('enroll', {name: 'Test'}), (error) => {
    assert.match(error.message, /session expired or was rejected.*Ctrl\+F5/);
    assert.ok(!error.message.includes(tokenA));
    return true;
  });
  assert.deepEqual(h.requests.map(operation), ['session', 'enroll']);
  assert.equal(h.timers.size, 0);
});

test('network failure after submission is not retried and warns to check the result first', async () => {
  const h = harness(async (_url, _options, number) => {
    if (number === 1) return response(200, {ok: true, csrf_token: tokenA});
    throw new TypeError('connection dropped');
  });
  await assert.rejects(h.api('enroll', {name: 'Test'}), /Check whether the change was saved before trying again/);
  assert.deepEqual(h.requests.map(operation), ['session', 'enroll']);
  assert.equal(h.timers.size, 0);
});

test('timeout during the POST uses the same deadline and never resubmits', async () => {
  let submitted;
  const reachedPost = new Promise((resolve) => { submitted = resolve; });
  const h = harness(async (_url, options, number) => {
    if (number === 1) return response(200, {ok: true, csrf_token: tokenA});
    submitted();
    return new Promise((_resolve, reject) => options.signal.addEventListener('abort', () => {
      reject(Object.assign(new Error('aborted'), {name: 'AbortError'}));
    }, {once: true}));
  });
  const change = h.api('settings', {analysis_fps: 12});
  await reachedPost;
  h.expire();
  await assert.rejects(change, /did not respond in time.*Check whether the change was saved/);
  assert.deepEqual(h.requests.map(operation), ['session', 'settings']);
  assert.deepEqual(h.deadlines, [30000]);
  assert.equal(h.timers.size, 0);
});

test('other server rejections are surfaced once without repeating a state-changing request', async () => {
  const h = harness(async (_url, _options, number) => number === 1
    ? response(200, {ok: true, csrf_token: tokenA})
    : response(403, {ok: false, message: 'Cross-origin requests are not allowed'}));
  await assert.rejects(h.api('enroll', {name: 'Test'}), /Cross-origin requests are not allowed/);
  assert.deepEqual(h.requests.map(operation), ['session', 'enroll']);
});
