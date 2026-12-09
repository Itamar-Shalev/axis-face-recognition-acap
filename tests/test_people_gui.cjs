'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const test = require('node:test');
const vm = require('node:vm');

// Execute the shipped profile controllers. Replace only DOM, image decoding and
// the authenticated API boundary; the transformations and mutation payloads are
// the application code, including asynchronous photo selection and error paths.
const source = fs.readFileSync(path.join(__dirname, '../app/html/app.js'), 'utf8');
function section(name) {
  const start = source.indexOf('// BEGIN ' + name);
  const end = source.indexOf('// END ' + name);
  assert.ok(start >= 0 && end > start, name + ' markers');
  return source.slice(start, end);
}

class Element {
  constructor(tag = 'div') {
    this.tagName = tag.toUpperCase(); this.children = []; this.attributes = new Map(); this.dataset = {};
    this.events = new Map(); this.value = ''; this.checked = false; this.disabled = false; this.hidden = false;
    this.textContent = ''; this.open = false; this.parentNode = null;
  }
  append(...children) {
    for (const child of children) {
      if (child.tagName === '#FRAGMENT') this.append(...child.children);
      else { child.parentNode = this; this.children.push(child); }
    }
  }
  replaceChildren(...children) { this.children = []; this.append(...children); }
  setAttribute(name, value) { this.attributes.set(name, String(value)); }
  removeAttribute(name) { this.attributes.delete(name); }
  hasAttribute(name) { return this.attributes.has(name); }
  addEventListener(name, callback) { this.events.set(name, callback); }
  querySelectorAll(selector) {
    const descendants = this.children.flatMap((child) => [child, ...child.querySelectorAll('*')]);
    if (selector === '*') return descendants;
    if (selector === 'input:checked') return descendants.filter((child) => child.tagName === 'INPUT' && child.checked);
    return descendants.filter((child) => child.tagName === selector.toUpperCase());
  }
  showModal() { this.open = true; }
  close() { this.open = false; }
  focus() { this.focused = true; }
  reportValidity() { return true; }
}

const clone = (value) => JSON.parse(JSON.stringify(value));
const group = (id, name, member_count = 0) => ({id, name, member_count});
const person = (overrides = {}) => ({id: 'p1', name: 'Itamar', templates: 2, portrait_url: '', group_ids: [], references: [
  {id: 'r1', has_image: false, primary: false}, {id: 'r2', has_image: true, primary: true},
], ...overrides});

function harness(options = {}) {
  const elements = new Map();
  const $ = (id) => { if (!elements.has(id)) { const item = new Element(id.includes('name') || id.includes('file') ? 'input' : id.includes('dialog') ? 'dialog' : 'div'); item.id = id; elements.set(id, item); } return elements.get(id); };
  const state = {snapshot: {people: [person()], groups: [group('g1', 'Employees'), group('g2', 'Authorized')]},
    connected: true, personId: 'p1', profileWorking: false, profileDirty: false,
    photoGeneration: 0, photoUpload: null, renderKeys: {}, groupEditId: null, groupsWorking: false};
  const requests = [], errors = [], toasts = [], revoked = [], drawings = [], encodings = [];
  let bitmapClosed = 0, prepareCount = 0, renderCount = 0;
  const bitmap = {width: options.width ?? 2400, height: options.height ?? 3200, close() { bitmapClosed += 1; }};
  const document = {
    createElement(tag) {
      const el = new Element(tag);
      if (tag === 'canvas') {
        el.getContext = () => options.noContext ? null : {fillRect() {}, drawImage(...args) { drawings.push(args.slice(1)); }};
        el.toBlob = (resolve, type, quality) => {
          encodings.push({type, quality});
          const bytes = new Uint8Array(options.blobSizes?.[encodings.length - 1] ?? 900);
          resolve(options.noBlob ? null : new Blob([bytes], {type}));
        };
      }
      return el;
    },
    createDocumentFragment() { return new Element('#fragment'); },
  };
  for (const id of ['person-add-photo', 'person-upload-photo', 'person-cancel-photo', 'rename-person', 'delete-person', 'profile-manage-groups', 'group-save', 'group-cancel-edit']) {
    const element = $(id); element.tagName = 'BUTTON';
  }
  $('person-dialog').append($('person-name'), $('person-groups'), $('person-references'), $('person-add-photo'), $('person-upload-photo'), $('person-cancel-photo'), $('rename-person'), $('delete-person'), $('profile-manage-groups'));
  $('groups-dialog').append($('group-name'), $('group-save'), $('group-cancel-edit'), $('groups-list'));
  const context = vm.createContext({
    $, state, document, Uint8Array, Blob, Set, String, Number,
    btoa: (value) => Buffer.from(value, 'binary').toString('base64'),
    URL: {createObjectURL() { return 'blob:test-' + prepareCount; }, revokeObjectURL(url) { revoked.push(url); }},
    async createImageBitmap(file, opts) {
      prepareCount += 1;
      assert.equal(opts.imageOrientation, 'from-image');
      if (options.decode) return options.decode(file, bitmap);
      if (options.decodeError) throw new Error('decode failed');
      return bitmap;
    },
    node(tag, className, text) { const el = new Element(tag); el.className = className || ''; el.textContent = text ?? ''; return el; },
    icon(name) { const el = new Element('svg'); el.icon = name; return el; },
    image(operation, id, alt) { const el = new Element('img'); el.operation = operation; el.imageId = id; el.alt = alt; return el; },
    integer: (value) => String(value ?? '—'),
    renderPeople() { renderCount += 1; },
    requestRefresh() {},
    setError(id, message) { $(id).textContent = message; if (message) errors.push(message); },
    toast(message) { toasts.push(message); },
    onlineButton(button, unavailable = false) { button.disabled = !state.connected || unavailable; return button; },
    async busy(button, callback, errorId) { try { await callback(); } catch (error) { $(errorId).textContent = error.message; errors.push(error.message); } },
    async api(op, payload) { requests.push({op, payload: clone(payload)}); return options.api ? options.api(op, payload, state) : {ok: true}; },
    confirm(title, message, label, action) { context.confirmation = {title, message, label, action}; },
  });
  vm.runInContext(section('PEOPLE HELPERS') + '\n' + section('PEOPLE CONTROLS') + '\nglobalThis.gui = {filterPeople,primaryReference,profilePayload,prepareReferencePhoto,openPerson,renderProfile,selectPersonPhoto,uploadPersonPhoto,savePerson,openGroups,saveGroup,renderGroups,renderGroupFilter,clearPhotoSelection};', context);
  return {gui: context.gui, context, $, state, requests, errors, toasts, revoked, drawings, encodings,
    get bitmapClosed() { return bitmapClosed; }, get prepareCount() { return prepareCount; }, get renderCount() { return renderCount; }};
}

const submit = () => ({preventDefault() {}});
const file = (overrides = {}) => ({name: 'portrait.jpg', type: 'image/jpeg', size: 4000, ...overrides});

test('person search combines name and group membership, including legacy ungrouped people', () => {
  const h = harness();
  const people = [person({id: 'p1', group_ids: ['g1', 'g2']}), person({id: 'p2', name: 'Kim', group_ids: []}), person({id: 'p3', name: 'TAMAR', group_ids: ['g2']})];
  assert.deepEqual(clone(h.gui.filterPeople(people, 'tamar', 'g2')).map((p) => p.id), ['p1', 'p3']);
  assert.deepEqual(clone(h.gui.filterPeople(people, '', 'ungrouped')).map((p) => p.id), ['p2']);
  assert.equal(h.gui.filterPeople(people, '', 'missing').length, 0);
});

test('profile payload trims names, deduplicates groups, and rejects removed groups', () => {
  const h = harness();
  assert.deepEqual(clone(h.gui.profilePayload('p1', '  Itamar  ', ['g1', 'g1', 'g2'], h.state.snapshot.groups)), {id: 'p1', name: 'Itamar', group_ids: ['g1', 'g2']});
  assert.throws(() => h.gui.profilePayload('p1', 'Itamar', ['gone'], h.state.snapshot.groups), /no longer exists/);
  assert.throws(() => h.gui.profilePayload('p1', ' \t ', [], []), /Enter/);
  assert.throws(() => h.gui.profilePayload('p1', 'Bad\nName', [], []), /control/);
});

test('upload prepares oriented JPEG, preserves aspect ratio and caps the long side at 1600', async () => {
  const h = harness();
  const prepared = await h.gui.prepareReferencePhoto(file({type: 'image/png', name: 'photo.png'}));
  assert.equal(prepared.width, 1200); assert.equal(prepared.height, 1600);
  assert.deepEqual(h.drawings, [[0, 0, 1200, 1600]]);
  assert.deepEqual(h.encodings, [{type: 'image/jpeg', quality: 0.92}]);
  assert.equal(prepared.blob.type, 'image/jpeg');
  assert.equal(Buffer.from(prepared.image_base64, 'base64').length, 900);
  assert.equal(h.bitmapClosed, 1);
});

test('upload does not enlarge small images and supports blank file MIME with known extension', async () => {
  const h = harness({width: 640, height: 480});
  const photo = await h.gui.prepareReferencePhoto(file({type: '', name: 'PHOTO.JPEG'}));
  assert.equal(photo.width, 640); assert.equal(photo.height, 480);
});

test('unsupported and oversized files are rejected before decoding or sending to the camera', async () => {
  const h = harness();
  await assert.rejects(h.gui.prepareReferencePhoto(file({type: 'image/svg+xml', name: 'photo.svg'})), /JPEG, PNG, or WebP/);
  await assert.rejects(h.gui.prepareReferencePhoto(file({type: '', name: 'photo.txt'})), /JPEG, PNG, or WebP/);
  await assert.rejects(h.gui.prepareReferencePhoto(file({size: 13 * 1024 * 1024})), /12 MiB/);
  assert.equal(h.prepareCount, 0); assert.equal(h.requests.length, 0);
});

test('invalid dimensions, decode failures and missing canvas support produce actionable errors', async () => {
  for (const options of [{width: 32}, {width: 10000, height: 10000}, {noContext: true}]) {
    const h = harness(options); await assert.rejects(h.gui.prepareReferencePhoto(file())); assert.equal(h.bitmapClosed, 1);
  }
  await assert.rejects(harness({decodeError: true}).gui.prepareReferencePhoto(file()), /could not be opened/);
});

test('JPEG payload never exceeds two MiB and null encoder output is rejected', async () => {
  const h = harness({blobSizes: [3 * 1024 * 1024, 1500]});
  assert.equal((await h.gui.prepareReferencePhoto(file())).blob.size, 1500);
  assert.deepEqual(h.encodings.map((entry) => entry.quality), [0.92, 0.82]);
  await assert.rejects(harness({blobSizes: [3 * 1024 * 1024, 3 * 1024 * 1024]}).gui.prepareReferencePhoto(file()), /too large/);
  await assert.rejects(harness({noBlob: true}).gui.prepareReferencePhoto(file()), /too large/);
});

test('legacy person profile shows each reference and makes the stored primary portrait visible', () => {
  const h = harness(); h.gui.openPerson('p1');
  assert.equal(h.$('person-dialog').open, true);
  assert.equal(h.$('person-references').children.length, 2);
  const legacy = h.$('person-references').children[0];
  assert.equal(legacy.querySelectorAll('img').length, 0);
  assert.ok(legacy.querySelectorAll('*').some((element) => element.textContent === 'Original photo not stored'));
  assert.equal(h.$('person-portrait').children[0].operation, 'reference');
  assert.equal(h.$('person-portrait').children[0].imageId, 'r2');
  assert.equal(h.$('person-add-photo').disabled, false);
});

test('photo-less imported person gets an explicit add-photo state and keeps recognition references', () => {
  const h = harness(); h.state.snapshot.people = [person({references: [{id: 'r1', has_image: false, primary: false}], templates: 1})];
  h.gui.openPerson('p1');
  assert.ok(h.$('person-portrait').children.some((element) => element.textContent === 'No profile photo'));
  const remove = h.$('person-references').querySelectorAll('button')[0];
  assert.equal(remove.disabled, true, 'cannot remove the only recognition reference');
});

test('saving a profile submits the selected group ids with the edited display name', async () => {
  const h = harness({api(_op, payload, state) { return {ok: true, people: [{...state.snapshot.people[0], name: payload.name, group_ids: payload.group_ids}], groups: state.snapshot.groups}; }});
  h.gui.openPerson('p1'); h.$('person-name').value = ' New name ';
  h.$('person-groups').querySelectorAll('input')[1].checked = true;
  await h.gui.savePerson(submit());
  assert.deepEqual(h.requests, [{op: 'person_update', payload: {id: 'p1', name: 'New name', group_ids: ['g2']}}]);
  assert.equal(h.$('person-name').value, 'New name'); assert.equal(h.state.profileDirty, false);
  assert.equal(h.state.profileWorking, false); assert.equal(h.$('rename-person').disabled, false);
});

test('opening profile and selecting photo do not persist until Add as reference is pressed', async () => {
  const h = harness({api(op, _payload, state) { assert.equal(op, 'person_upload'); return {ok: true, people: state.snapshot.people, groups: state.snapshot.groups}; }});
  h.gui.openPerson('p1');
  await h.gui.selectPersonPhoto({target: {files: [file()], value: 'file'}});
  assert.equal(h.requests.length, 0); assert.equal(h.$('person-upload-photo').disabled, false);
  await h.gui.uploadPersonPhoto();
  assert.equal(h.requests.length, 1); assert.equal(h.requests[0].op, 'person_upload');
  assert.equal(h.requests[0].payload.person_id, 'p1');
  assert.equal(Buffer.from(h.requests[0].payload.image_base64, 'base64').length, 900);
  assert.equal(h.state.photoUpload, null); assert.equal(h.revoked.length, 1);
  assert.equal(h.$('photo-upload-panel').hidden, true);
});

test('failed upload keeps its preview, reports the camera error, and never retries automatically', async () => {
  const h = harness({api() { throw new Error('Exactly one clear face is required.'); }});
  h.gui.openPerson('p1'); await h.gui.selectPersonPhoto({target: {files: [file()]}});
  await h.gui.uploadPersonPhoto();
  assert.equal(h.requests.length, 1); assert.ok(h.state.photoUpload);
  assert.match(h.$('person-error').textContent, /Exactly one clear face/);
  assert.equal(h.$('person-upload-photo').disabled, false);
});

test('an old asynchronous file selection cannot replace a newer profile or cancelled selection', async () => {
  let finish;
  const h = harness({decode(_file, bitmap) { return new Promise((resolve) => { finish = () => resolve(bitmap); }); }});
  h.gui.openPerson('p1'); const pending = h.gui.selectPersonPhoto({target: {files: [file()]}});
  h.gui.clearPhotoSelection(); finish(); await pending;
  assert.equal(h.state.photoUpload, null); assert.equal(h.$('photo-upload-panel').hidden, true); assert.equal(h.requests.length, 0);
});

test('reference primary action uses the selected reference id and does not replace other references', async () => {
  const h = harness(); h.state.snapshot.people[0].references[0].has_image = true;
  h.gui.openPerson('p1');
  const primaryButton = h.$('person-references').querySelectorAll('button').find((element) => element.textContent === 'Use as profile');
  await primaryButton.events.get('click')();
  assert.deepEqual(h.requests, [{op: 'person_reference_primary', payload: {person_id: 'p1', reference_id: 'r1'}}]);
});

test('reference removal is explicit and preserves the person and other reference records', async () => {
  const h = harness(); h.gui.openPerson('p1');
  const remove = h.$('person-references').querySelectorAll('button')[0];
  remove.events.get('click')(); assert.equal(h.requests.length, 0);
  assert.match(h.context.confirmation.message, /other references will remain/);
  await h.context.confirmation.action();
  assert.deepEqual(h.requests, [{op: 'person_reference_delete', payload: {person_id: 'p1', reference_id: 'r1'}}]);
});

test('group create and rename preserve ids and submit through the mutation helper', async () => {
  const h = harness(); h.gui.openGroups(); h.$('group-name').value = ' Employees ';
  await h.gui.saveGroup(submit());
  assert.deepEqual(h.requests[0], {op: 'group_save', payload: {name: 'Employees'}});
  const rename = h.$('groups-list').querySelectorAll('button').find((button) => button.textContent === 'Rename');
  rename.events.get('click')(); h.$('group-name').value = 'Staff'; await h.gui.saveGroup(submit());
  assert.deepEqual(h.requests[1], {op: 'group_save', payload: {id: 'g1', name: 'Staff'}});
});

test('group deletion needs explicit action and never issues person_delete', async () => {
  const h = harness(); h.gui.openGroups();
  const remove = h.$('groups-list').querySelectorAll('button').find((button) => button.attributes.get('aria-label')?.startsWith('Delete group'));
  remove.events.get('click')(); assert.equal(h.requests.length, 0);
  assert.match(h.context.confirmation.message, /all their photos will remain/);
  await h.context.confirmation.action();
  assert.deepEqual(h.requests, [{op: 'group_delete', payload: {id: 'g1'}}]);
});

test('polling group changes does not overwrite unsaved name or current membership selection', () => {
  const h = harness(); h.gui.openPerson('p1');
  h.$('person-name').value = 'Unsaved name'; h.$('person-groups').querySelectorAll('input')[0].checked = true;
  h.state.snapshot.groups.push(group('g3', 'Visitors')); h.gui.renderProfile(false);
  assert.equal(h.$('person-name').value, 'Unsaved name');
  assert.deepEqual(h.$('person-groups').querySelectorAll('input:checked').map((input) => input.value), ['g1']);
  assert.equal(h.$('person-groups').querySelectorAll('input').length, 3);
});
