'use strict';

const assert = require('node:assert/strict');
const {webcrypto} = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const test = require('node:test');
const vm = require('node:vm');

const source = fs.readFileSync(path.resolve(__dirname, '../app/html/gallery.js'), 'utf8');
const fileGlobals = {crypto: webcrypto, Blob, TextEncoder, TextDecoder, Uint8Array};
const formats = vm.runInNewContext(source.slice(source.indexOf('// BEGIN GALLERY FORMATS'),
  source.indexOf('// END GALLERY FORMATS')) +
  '\n({sealGallery,readGallery,historyCsv,photoArchive,allResults})', fileGlobals);
const gallery = {format: 'face-recognition-lab-backup', version: 1,
  gallery: {people: [{name: 'Synthetic portrait', notes: 'בדיקה'}], groups: []}, images: {}};
const clone = (value) => JSON.parse(JSON.stringify(value));

test('browser backup authenticates the complete encrypted payload and uses a fresh salt and IV', async () => {
  const phrase = 'example phrase for local testing';
  const first = await formats.sealGallery(gallery, phrase);
  const second = await formats.sealGallery(gallery, phrase);
  const bytes = Buffer.from(await first.arrayBuffer());
  assert.notEqual(bytes.compare(Buffer.from(await second.arrayBuffer())), 0);
  assert.equal(bytes.includes('Synthetic portrait'), false);
  assert.deepEqual(clone(await formats.readGallery(first, phrase)), gallery);
  await assert.rejects(formats.readGallery(first, 'wrong passphrase'), /passphrase/);
  bytes[bytes.length - 3] ^= 0x40;
  await assert.rejects(formats.readGallery(new Blob([bytes]), phrase), /damaged backup/);
  await assert.rejects(formats.sealGallery(gallery, 'short'), /12 characters/);
});

test('v0.3 JSON is importable, corrupt and oversized files are rejected', async () => {
  assert.deepEqual(clone(await formats.readGallery(new Blob([JSON.stringify(gallery)]), '')), gallery);
  await assert.rejects(formats.readGallery(new Blob(['{}'])), /supported gallery/);
  await assert.rejects(formats.readGallery(new Blob(['not a backup'])), /legacy gallery/);
  await assert.rejects(formats.readGallery({size: 64 * 1024 * 1024 + 1}), /64 MiB/);
});

test('CSV handles quotes, Hebrew, formula-like names, negative cosine scores and unknown quality', async () => {
  const csv = await formats.historyCsv([{id: 'test', name: '  =TEST("בדיקה")', similarity: -0.1}]).text();
  assert.ok(csv.includes('"\'  =TEST(""בדיקה"")"'));
  assert.ok(csv.includes('"-0.1"'));
  assert.equal(csv.split('\r\n').length, 2);
  assert.ok(!csv.includes('undefined'));
});

test('history export visits every page with the same filters, rejects duplicate or moving boundaries', async () => {
  const records = Array.from({length: 503}, (_, i) => ({id: 'test' + i}));
  const readPage = async ({offset, limit, group_id}) => {
    assert.equal(group_id, 'g-test');
    return {total: records.length, captures: records.slice(offset, offset + limit)};
  };
  const filters = {group_id: 'g-test'};
  assert.deepEqual(clone(await formats.allResults(readPage, filters)), records);
  await assert.rejects(formats.allResults(async (options) => options.limit === 1 ?
    {total: records.length, captures: [{id: 'newer'}]} : readPage(options), filters), /changed/);
  records[250] = records[249];
  await assert.rejects(formats.allResults(readPage, filters), /changed/);
});

test('selected-photo ZIP uses generated paths, valid CRC-32, local and central directory offsets', async () => {
  const sample = Buffer.from('123456789');
  const archive = formats.photoArchive([sample, sample]);
  const bytes = Buffer.from(await archive.arrayBuffer());
  const end = bytes.length - 22;
  assert.equal(bytes.readUInt32LE(end), 0x06054b50);
  assert.equal(bytes.readUInt16LE(end + 10), 2);
  let index = bytes.readUInt32LE(end + 16);
  assert.equal(end - index, bytes.readUInt32LE(end + 12));
  for (let i = 1; i <= 2; i++) {
    assert.equal(bytes.readUInt32LE(index), 0x02014b50);
    const local = bytes.readUInt32LE(index + 42);
    assert.equal(bytes.readUInt32LE(local), 0x04034b50);
    assert.equal(bytes.readUInt32LE(local + 14), 0xcbf43926);
    assert.equal(bytes.readUInt32LE(index + 16), 0xcbf43926);
    const nameSize = bytes.readUInt16LE(index + 28);
    assert.equal(bytes.subarray(local + 30, local + 30 + nameSize).toString(), 'capture-0' + i + '.jpg');
    const start = local + 30 + nameSize;
    assert.deepEqual(bytes.subarray(start, start + bytes.readUInt32LE(local + 18)), sample);
    index += 46 + nameSize;
  }
  assert.equal(index, end);
  assert.throws(() => formats.photoArchive(Array(21).fill(sample)), /20 captures/);
});

// Minimal DOM boundary for the production module. No camera, saved gallery
// or browser profile is consulted. Events drive exactly the shipped handlers.
function harness(api) {
  const nodes = [];
  class Element {
    constructor(tag) {
      this.tagName = tag; this.children = []; this.handlers = {}; this.value = ''; this.dataset = {};
      this.classList = {contains() { return false; }}; nodes.push(this);
    }
    replaceChildren(...children) { this.children = children; }
    addEventListener(type, fn) { this.handlers[type] = fn; }
    append(...children) { this.children.push(...children); }
    add(option) { this.append(option); }
    before(...elements) { this.beforeElements = elements; }
    after(...elements) { this.afterElements = elements; }
    reportValidity() { return true; }
    setAttribute(name, value) { this[name] = value; }
    fire(name, detail) { return this.handlers[name]({preventDefault() {}, detail}); }
    focus() {}
    showModal() { this.open = true; }
    close() { this.open = false; this.fire('close'); }
    reset() {}
    remove() { this.removed = true; }
    get elements() { return []; }
  }
  const $ = (id) => nodes.find((node) => node.id === id) || Object.assign(new Element('div'), {id});
  const document = Object.assign(new Element('document'), {
    documentElement: new Element('html'), body: new Element('body'), createElement: (tag) => new Element(tag),
    querySelector: $,
    querySelectorAll() { return []; },
  });
  const window = {crypto: webcrypto};
  const errors = [];
  const snapshot = {people: [], groups: [], captures: [{id: 'recent'}]};
  const state = {snapshot, selected: new Set(), connected: true, view: 'captures', captureFilter: 'all'};
  const lab = {state, $, api, onlineButton: (btn, off) => { btn.disabled = !!off; }, renderCaptures() {},
    renderPeople() {}, updateSelection() {}, toast(message) { errors.push(message); }};
  vm.runInNewContext(source, {...fileGlobals, document, window, Option: class {
    constructor(label, value) { this.textContent = label; this.value = value; }
  }});
  window.initLabGallery(lab);
  return {$, state, nodes, document, errors, snapshot, gallery: state.gallery};
}

test('history query maps percent to cosine, preserves older selections and ignores stale responses', async () => {
  const requests = [];
  const h = harness((op, body, params) => new Promise((resolve) => requests.push({op, body, params, resolve})));
  h.document.fire('facelab:snapshot', h.snapshot);
  const form = h.nodes.find((el) => el.tagName === 'form');
  h.$('history-query').value = '  בדיקה  ';
  h.$('history-similarity').value = '62';
  h.$('history-quality').value = '72';
  h.$('history-from').value = '2026-12-09';
  h.state.captureFilter = 'known';
  form.fire('submit');
  assert.equal(requests.length, 2);
  assert.equal(requests[1].op, 'history'); assert.equal(requests[1].body, undefined);
  assert.deepEqual(clone(requests[1].params), {q: 'בדיקה', state: 'recognized', from: '2026-12-09',
    min_similarity: 0.62, min_quality: '72', offset: 0, limit: 36});
  requests[1].resolve({total: 1, captures: [{id: 'old'}]});
  await new Promise((done) => setImmediate(done));
  requests[0].resolve({total: 0, captures: []});
  await new Promise((done) => setImmediate(done));
  assert.equal(h.state.historyPage[0].id, 'old');
  h.state.selected.add('old'); h.gallery.select(h.state.historyPage[0], true);
  h.state.historyPage = [];
  assert.equal(h.gallery.findCapture('old').id, 'old');
  h.state.selected.clear(); h.gallery.pruneSelection();
  assert.equal(h.gallery.findCapture('old'), undefined);
});

test('profile validity, UTF-8 note bounds, search and paging work for large galleries', () => {
  const h = harness();
  const people = Array.from({length: 1000}, (_, i) => ({id: i, name: 'Name ' + i, enabled: i % 2 === 0, templates: 1}));
  assert.equal(h.gallery.peoplePage(people).length, 36);
  h.$('people-status').value = 'disabled';
  assert.ok(h.gallery.peoplePage(people).every((p) => !p.enabled));
  const fields = {enabled: false, notes: 'עברית', valid_from: '2026-01-01', valid_until: '2026-02-01'};
  h.gallery.fillProfile(fields);
  assert.deepEqual(clone(h.gallery.profileFields()), fields);
  h.$('person-from').value = '2026-03-01';
  assert.throws(() => h.gallery.profileFields(), /date range/);
  h.$('person-from').value = '';
  h.$('person-notes').value = 'א'.repeat(513);
  assert.throws(() => h.gallery.profileFields(), /1024 UTF-8/);
});

test('a duplicate warning is not an automatic retry and other failures are never replayed', async () => {
  const calls = [];
  const h = harness(async (op, payload) => {
    calls.push([op, clone(payload)]);
    if (!payload.allow_duplicate) throw Object.assign(new Error('review'), {code: 'possible_duplicate'});
    return {ok: true};
  });
  const pending = h.gallery.checkedWrite('enroll', {name: 'Test'});
  await new Promise((done) => setImmediate(done));
  assert.equal(calls.length, 1);
  const dialog = h.nodes.find((el) => el.tagName === 'dialog' && el.open);
  assert.ok(dialog);
  await dialog.children[1].fire('submit');
  await pending;
  assert.deepEqual(calls, [['enroll', {name: 'Test'}], ['enroll', {name: 'Test', allow_duplicate: true}]]);
  let count = 0;
  const failed = harness(async () => { count++; throw new Error('timeout'); });
  await assert.rejects(failed.gallery.checkedWrite('person_upload', {}), /timeout/);
  assert.equal(count, 1);
});

for (const version of ['0.3.0', '0.4.0']) {
  test('restore preview requires matching camera version when connected to ' + version, async () => {
    const calls = [];
    const h = harness(async (op) => { calls.push(op); return {version}; });
    await h.gallery.openBackup(new Blob([JSON.stringify(gallery)]));
    const dialog = h.nodes.find((el) => el.tagName === 'dialog' && el.open);
    assert.ok(dialog);
    await dialog.children[1].fire('submit');
    assert.deepEqual(calls, ['state']);
    const error = dialog.children[1].children[1];
    assert.equal(error.hidden, false);
    assert.match(error.textContent, /version differ/);
  });
}

test('capture CSV preserves focus and crop dimensions without inventing scores for legacy images', async () => {
  const csv = await formats.historyCsv([
    {id:'current', quality:{focus:0, crop_width:304, crop_height:380}},
    {id:'legacy', quality:{blur:93}}
  ]).text();
  const [header, current, legacy] = csv.split('\r\n');
  assert.match(header, /,focus,crop_width,crop_height$/);
  assert.match(current, /,"0","304","380"$/);
  assert.match(legacy, /,"","",""$/);
});
