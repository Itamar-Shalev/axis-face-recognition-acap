'use strict';

(() => {
  // BEGIN GALLERY FORMATS
  // Private backups are a versioned binary format, not base64 JSON. All key
  // derivation stays in this tab. The authenticated header fixes the KDF and
  // prevents an untrusted file from choosing an expensive work factor.
  const encoder = new TextEncoder();
  const magic = encoder.encode('FRLAB01\n');
  const backupLimit = 64 * 1024 * 1024;
  const hasHeader = (data) => magic.every((byte, index) => data[index] === byte);
  async function backupKey(passphrase, salt) {
    if (!crypto.subtle) throw new Error('Open the camera over HTTPS to use encrypted backups.');
    const base = await crypto.subtle.importKey('raw', encoder.encode(passphrase), 'PBKDF2', false, ['deriveKey']);
    return crypto.subtle.deriveKey({name: 'PBKDF2', hash: 'SHA-256', salt, iterations: 600000},
      base, {name: 'AES-GCM', length: 256}, false, ['encrypt', 'decrypt']);
  }
  async function sealGallery(gallery, passphrase) {
    if (passphrase.length < 12) throw new Error('Use at least 12 characters.');
    const plain = encoder.encode(JSON.stringify(gallery));
    if (plain.length > backupLimit - 128) throw new Error('The gallery exceeds the 64 MiB import limit.');
    const salt = crypto.getRandomValues(new Uint8Array(16));
    const iv = crypto.getRandomValues(new Uint8Array(12));
    const key = await backupKey(passphrase, salt);
    const data = await crypto.subtle.encrypt({name: 'AES-GCM', iv, additionalData: magic}, key, plain);
    return new Blob([magic, salt, iv, data], {type: 'application/octet-stream'});
  }
  async function readGallery(file, passphrase) {
    if (!file.size || file.size > backupLimit) throw new Error('Choose a gallery backup of up to 64 MiB.');
    let data = new Uint8Array(await file.arrayBuffer());
    if (hasHeader(data)) {
      if (data.length < 52 || !passphrase) throw new Error('Choose a valid backup and enter its passphrase.');
      const key = await backupKey(passphrase, data.subarray(8, 24));
      try {
        data = await crypto.subtle.decrypt({name: 'AES-GCM', additionalData: magic, iv: data.subarray(24, 36)}, key, data.subarray(36));
      } catch (_) { throw new Error('Incorrect passphrase or damaged backup. No changes were made.'); }
    }
    let restored;
    try { restored = JSON.parse(new TextDecoder('utf-8', {fatal: true}).decode(data)); }
    catch (_) { throw new Error('Choose a Face Recognition Lab backup or legacy gallery JSON.'); }
    const content = restored?.format === 'face-recognition-lab-backup' ? restored.gallery : restored;
    if (!Array.isArray(content?.people)) throw new Error('This file does not contain a supported gallery.');
    return restored;
  }

  function csvCell(value) {
    let text = String(value ?? '');
    if (typeof value === 'string' && /^[\s\uFEFF]*[=+@\-\t\r\n]/u.test(text)) text = "'" + text;
    return '"' + text.replaceAll('"', '""') + '"';
  }
  function historyCsv(rows) {
    const fields = ['id', 'timestamp', 'state', 'name', 'person_id', 'group_ids', 'zone', 'review',
      'detection_score', 'similarity', 'quality_score', 'face_width', 'sharpness', 'focus', 'crop_width', 'crop_height'];
    const lines = [fields.join(',')];
    for (const item of rows) {
      const flat = {...item, group_ids: (item.group_ids || []).join(' '), quality_score: item.quality?.score,
        face_width: item.quality?.face_width, sharpness: item.quality?.blur,
        focus: Number.isFinite(item.quality?.focus) && item.quality.focus >= 0 ? item.quality.focus : '',
        crop_width: item.quality?.crop_width, crop_height: item.quality?.crop_height};
      lines.push(fields.map((field) => csvCell(flat[field])).join(','));
    }
    return new Blob(['\ufeff' + lines.join('\r\n')], {type: 'text/csv;charset=utf-8'});
  }

  // Small uncompressed ZIP archives. JPEGs are already compressed. Only
  // generated ASCII entry names are permitted, independent of gallery names.
  function photoArchive(entries) {
    if (!entries.length || entries.length > 20) throw new Error('Select 1–20 captures.');
    const files = [], index = [];
    let offset = 0, directoryBytes = 0;
    for (const [i, bytes] of entries.entries()) {
      if (!bytes.byteLength || bytes.byteLength > 2 * 1024 * 1024) throw new Error('Invalid capture size.');
      const name = encoder.encode('capture-' + String(i + 1).padStart(2, '0') + '.jpg');
      let crc = 0xffffffff;
      for (const byte of bytes) {
        crc ^= byte;
        for (let bit = 0; bit < 8; ++bit) crc = (crc >>> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
      }
      const shared = new DataView(new ArrayBuffer(26));
      shared.setUint16(0, 20, true); shared.setUint16(8, 33, true); // 1980-01-01
      shared.setUint32(10, ~crc, true);
      shared.setUint32(14, bytes.length, true); shared.setUint32(18, bytes.length, true);
      shared.setUint16(22, name.length, true);
      const local = new DataView(new ArrayBuffer(30));
      local.setUint32(0, 0x04034b50, true);
      new Uint8Array(local.buffer, 4).set(new Uint8Array(shared.buffer));
      const central = new DataView(new ArrayBuffer(46));
      central.setUint32(0, 0x02014b50, true); central.setUint16(4, 20, true);
      new Uint8Array(central.buffer, 6).set(new Uint8Array(shared.buffer));
      central.setUint32(42, offset, true);
      files.push(local.buffer, name, bytes); index.push(central.buffer, name);
      offset += local.byteLength + name.length + bytes.length;
      directoryBytes += central.byteLength + name.length;
    }
    const end = new DataView(new ArrayBuffer(22));
    end.setUint32(0, 0x06054b50, true);
    end.setUint16(8, entries.length, true); end.setUint16(10, entries.length, true);
    end.setUint32(12, directoryBytes, true); end.setUint32(16, offset, true);
    return new Blob([...files, ...index, end.buffer], {type: 'application/zip'});
  }

  async function allResults(readPage, params) {
    const items = [], ids = new Set();
    const changed = () => { throw new Error('History changed during export. Refresh and try again.'); };
    let total;
    do {
      const page = await readPage({...params, offset: items.length, limit: 250});
      if (total === undefined) total = page.total;
      if (!Number.isSafeInteger(total) || total < 0 || total > 10000 || total !== page.total ||
          !Array.isArray(page.captures) || (!page.captures.length && total)) changed();
      for (const item of page.captures) {
        if (!item.id || ids.has(item.id) || items.length >= total) changed();
        ids.add(item.id); items.push(item);
      }
    } while (items.length < total);
    if (items.length > 250) {
      const first = await readPage({...params, offset: 0, limit: 1});
      if (first.total !== total || first.captures[0]?.id !== items[0].id) changed();
    }
    return items;
  }
  // END GALLERY FORMATS

  window.initLabGallery = function (lab) {
    const {$, state, api, apiUrl, toast, requestRefresh, renderCaptures, renderPeople, downloadBlob,
      busy, onlineButton, applyPeopleMutation, prepareReferencePhoto, setError} = lab;
    const t = (en, he) => window.labText?.(en, he) ?? en;
    const element = (tag, cls = '', text = '') => {
      const el = document.createElement(tag); el.className = cls; el.textContent = text; return el;
    };
    const button = (text, fn, cls = 'button secondary') => {
      const el = element('button', cls, text); el.type = 'button';
      if (fn) el.addEventListener('click', fn);
      return el;
    };
    const input = (type, id, attrs = {}) => Object.assign(element('input'), {type, id, ...attrs});
    const select = (id, pairs) => {
      const el = element('select'); el.id = id;
      for (const [value, label] of pairs) el.add(new Option(label, value));
      return el;
    };
    const field = (caption, control, cls = 'field') => {
      const label = element('label', cls); label.append(element('span', '', caption), control); return label;
    };
    const dateStamp = () => new Date().toISOString().slice(0, 10);
    const reviewOptions = [['unreviewed', t('Not reviewed', 'לא נבדק')], ['correct', t('Correct', 'תקין')], ['wrong', t('Incorrect', 'שגוי')]];
    const profileStatuses = [['active', t('Active', 'פעיל')], ['disabled', t('Disabled', 'מושבת')],
      ['expired', t('Expired', 'פג תוקף')], ['scheduled', t('Scheduled', 'עתידי')]];
    const statusFor = (p) => p.enabled === false ? 'disabled' : p.active !== false ? 'active' :
      p.valid_from && p.valid_from > dateStamp() ? 'scheduled' : 'expired';

    function modal(title, action, onSubmit) {
      const dialog = element('dialog', 'app-dialog not-private gallery-modal');
      const header = element('div', 'dialog-heading');
      header.append(element('h2', '', title)); dialog.setAttribute('aria-label', title);
      const form = element('form');
      const body = element('div', 'dialog-body');
      const error = element('p', 'form-error'); error.hidden = true; error.setAttribute('role', 'alert');
      const actions = element('div', 'dialog-actions');
      const cancel = button(t('Cancel', 'ביטול'), () => dialog.close());
      const submit = button(action, null, 'button primary'); submit.type = 'submit';
      actions.append(cancel, submit); form.append(body, error, actions); dialog.append(header, form);
      let working = false;
      dialog.addEventListener('cancel', (e) => { if (working) e.preventDefault(); });
      dialog.addEventListener('close', () => { form.reset(); dialog.remove(); }, {once: true});
      form.addEventListener('submit', async (event) => {
        event.preventDefault();
        if (working) return;
        working = true; error.hidden = true;
        const controls = [...form.elements].filter((control) => !control.disabled);
        controls.forEach((c) => { c.disabled = true; });
        try { if (await onSubmit() !== false) dialog.close(); }
        catch (err) { error.hidden = false; error.textContent = err.message; }
        finally { working = false; controls.forEach((c) => { c.disabled = false; }); }
      });
      document.body.append(dialog);
      return {dialog, body, submit, cancel, show: () => dialog.showModal()};
    }
    function ask(title, message, action) {
      return new Promise((resolve) => {
        const ui = modal(title, action, () => { resolve(true); });
        ui.body.append(element('p', '', message));
        ui.dialog.addEventListener('close', () => resolve(false), {once: true});
        ui.show(); ui.cancel.focus();
      });
    }
    async function checkedWrite(op, payload) {
      try { return await api(op, payload); }
      catch (error) {
        if (error.code !== 'possible_duplicate') throw error;
        if (!await ask(t('Possible duplicate', 'כפילות אפשרית'), error.message,
          t('I verified this person', 'וידאתי את זהות האדם'))) throw new Error(t('Reference not added.', 'התמונה לא נוספה.'));
        return api(op, {...payload, allow_duplicate: true});
      }
    }

    // A query stays pinned while reviewing a page. The state poll continues
    // serving live results without replacing this page or dropping selections.
    const historyForm = element('form', 'panel gallery-query');
    const group = select('history-group', []), person = select('history-person', []);
    const fields = [
      ['q', t('Search history', 'חיפוש בהיסטוריה'), input('search', 'history-query', {maxLength: 96})],
      ['person_id', t('Person', 'אדם'), person], ['group_id', t('Group', 'קבוצה'), group],
      ['from', t('From · UTC', 'מתאריך · UTC'), input('date', 'history-from')],
      ['to', t('Through · UTC', 'עד תאריך · UTC'), input('date', 'history-to')],
      ['zone', t('Zone', 'אזור'), input('text', 'history-zone', {maxLength: 64})],
      ['min_quality', t('Min quality / 100', 'איכות מזערית מתוך 100'), input('number', 'history-quality', {min: 0, max: 100})],
      ['min_similarity', t('Min similarity %', 'דמיון מזערי באחוזים'), input('number', 'history-similarity', {min: 0, max: 100, step: 0.1})],
      ['review', t('Review', 'בדיקה'), select('history-review', [['', t('All results', 'כל התוצאות')], ...reviewOptions])],
    ];
    for (const [, caption, control] of fields) historyForm.append(field(caption, control));
    const actions = element('div', 'gallery-query-actions');
    const more = button(t('Filters', 'מסננים'), () => {
      const expanded = historyForm.classList.toggle('expanded');
      more.setAttribute('aria-expanded', String(expanded));
    }, 'button secondary gallery-expand');
    more.setAttribute('aria-expanded', 'false');
    historyForm.addEventListener('invalid', () => {
      historyForm.classList.toggle('expanded', true); more.setAttribute('aria-expanded', 'true');
    }, true);
    const apply = button(t('Search', 'חיפוש'), null, 'button primary'); apply.type = 'submit';
    const reset = button(t('Reset', 'איפוס'), () => {
      historyForm.reset(); document.querySelector('[data-capture-filter="all"]').click();
    }, 'button subtle');
    const advance = button(t('Next', 'הבא'), () => loadPage(offset + pageSize));
    const previous = button(t('Previous', 'הקודם'), () => loadPage(Math.max(0, offset - pageSize)));
    const reload = button(t('Refresh', 'רענון'), () => loadPage(offset));
    const csv = button(t('Results CSV', 'ייצוא תוצאות CSV'), () => busy(csv, exportResults));
    const summary = element('span', 'muted small'); summary.dir = 'auto'; summary.setAttribute('role', 'status');
    const bar = element('div', 'gallery-page');
    bar.append(summary, csv, reload, previous, advance);
    actions.append(more, reset, apply); historyForm.append(actions);
    $('capture-selection').before(historyForm, bar);
    const zip = button(t('Download ZIP', 'הורדת ZIP'), () => busy(zip, downloadSelection));
    $('capture-selection').append(zip);
    let offset = 0, total = 0, generation = 0, latest = '', lastOptions = '', filters = {}, loading = false;
    let enrollment = [], filtersDirty = false;
    historyForm.addEventListener('input', () => {
      filtersDirty = true; onlineButton(csv, true);
    });
    const pageSize = 36, selection = new Map();
    const readPage = (params) => api('history', undefined, params);
    const refresh = () => loadPage(offset);
    function syncControls() {
      onlineButton(previous, loading || !offset);
      onlineButton(advance, loading || offset + pageSize >= total);
      onlineButton(csv, loading || filtersDirty || !total);
      onlineButton(apply, loading); onlineButton(reload, loading);
    }
    function search() {
      if (!historyForm.reportValidity()) return;
      const next = {};
      for (const [key, , control] of fields) {
        const v = control.value.trim(); if (v) next[key] = key === 'min_similarity' ? Number(v) / 100 : v;
      }
      if (next.from && next.to && next.to < next.from) {
        toast(t('The end date must be on or after the start.', 'תאריך הסיום קודם להתחלה.'), 'error'); return;
      }
      if (state.captureFilter !== 'all') next.state = state.captureFilter === 'known' ? 'recognized' : 'unknown';
      filters = next; filtersDirty = false;
      const advanced = Object.keys(next).filter((key) => !['q', 'state'].includes(key)).length;
      more.textContent = t('Filters', 'מסננים') + (advanced ? ' · ' + advanced : '');
      loadPage(0);
    }
    historyForm.addEventListener('submit', (event) => { event.preventDefault(); search(); });
    document.querySelectorAll('[data-capture-filter]').forEach((el) => el.addEventListener('click', () => {
      // Wait for the base view to update its active segment.
      queueMicrotask(search);
    }));
    async function loadPage(at) {
      if (!state.connected || state.view !== 'captures' || document.hidden || isPrivate()) return;
      const current = ++generation;
      loading = true; syncControls(); summary.textContent = t('Loading…', 'טוען…');
      const observed = historyMarker(state.snapshot);
      try {
        const page = await readPage({...filters, offset: at, limit: pageSize});
        if (current !== generation) return;
        if (!Array.isArray(page.captures) || !Number.isSafeInteger(page.total)) throw new Error('Invalid history response.');
        if (at && at >= page.total) return loadPage(Math.max(0, Math.ceil(page.total / pageSize) - 1) * pageSize);
        offset = at; total = page.total; latest = observed;
        state.historyPage = page.captures; renderCaptures();
        summary.dir = total ? 'ltr' : 'auto';
        summary.textContent = total ? (at + 1) + '–' + (at + page.captures.length) + ' / ' + total.toLocaleString() :
          t('No results', 'אין תוצאות');
        reload.textContent = t('Refresh', 'רענון');
      } catch (error) {
        if (current !== generation) return;
        state.historyPage = []; total = offset = 0;
        renderCaptures(); summary.textContent = error.message;
      } finally { if (current === generation) { loading = false; syncControls(); } }
    }
    async function exportResults() {
      if (filtersDirty) throw new Error('Apply the updated filters before exporting.');
      const requested = filters, count = total;
      if (!await ask(t('Export search results?', 'לייצא את תוצאות החיפוש?') + ' · ' + count,
        t('The unencrypted CSV includes names, identifiers and scores from every matching page. Keep it private.',
          'קובץ ה־CSV אינו מוצפן ויכלול שמות, מזהים וציונים מכל עמודי החיפוש. יש לשמור עליו במקום בטוח.'),
        t('Export', 'ייצוא'))) return;
      const items = await allResults(readPage, requested);
      if (items.length !== count) throw new Error('Result count changed. Refresh and review the results before exporting.');
      downloadBlob(historyCsv(items), 'face-lab-history-' + dateStamp() + '.csv');
    }
    async function downloadSelection() {
      const ids = [...state.selected];
      if (!await ask(t('Download face photos?', 'להוריד תמונות פנים?'),
        t('Selected JPEGs will be saved in an unencrypted ZIP. Keep this file private.',
          'התמונות שנבחרו יישמרו בקובץ ZIP שאינו מוצפן. יש לשמור עליו במקום בטוח.'), t('Download', 'הורדה'))) return;
      const entries = [];
      for (const id of ids) {
        const response = await fetch(apiUrl('capture', {id}), {credentials: 'same-origin', mode: 'same-origin',
          redirect: 'error', cache: 'no-store', signal: AbortSignal.timeout(15000)});
        if (!response.ok || response.headers.get('content-type')?.split(';')[0] !== 'image/jpeg') {
          throw new Error('A selected capture has expired or is unavailable. Refresh and choose again.');
        }
        entries.push(new Uint8Array(await response.arrayBuffer()));
      }
      downloadBlob(photoArchive(entries), 'face-lab-photos-' + dateStamp() + '.zip');
    }
    function showPhoto(item) {
      const src = apiUrl('capture', {id: item.id});
      const ui = modal(item.name || t('Saved face', 'תמונה שמורה'), t('Download JPEG', 'הורדת JPEG'), () => {
        const link = element('a'); link.href = src; link.download = 'face-lab-' + item.id + '.jpg';
        document.body.append(link); link.click(); link.remove();
      });
      ui.dialog.className += ' gallery-lightbox';
      const dimensions = element('p');
      const img = element('img'); img.alt = item.timestamp;
      img.addEventListener('load', () => {
        dimensions.textContent = img.naturalWidth + ' × ' + img.naturalHeight + ' px · ' + new Date(item.timestamp).toLocaleString();
      });
      img.addEventListener('error', () => {
        dimensions.textContent = t('Photo no longer available.', 'התמונה כבר אינה זמינה.'); ui.submit.hidden = true;
      });
      img.src = src;
      ui.body.append(img, dimensions, element('p', '', t('JPEG downloads are unencrypted. Keep the file private.',
        'קובץ ה־JPEG אינו מוצפן. יש לשמור אותו במקום בטוח.')));
      ui.cancel.textContent = t('Close', 'סגירה'); ui.show();
    }
    function decorateCapture(body, item, thumb) {
      const preview = button('', () => showPhoto(item), 'gallery-expand-image');
      preview.setAttribute('aria-label', t('View saved image', 'הצגת התמונה השמורה') + ' · ' + item.timestamp);
      preview.title = t('View saved image', 'הצגת התמונה השמורה'); thumb.append(preview);
      const row = element('div', 'gallery-review');
      const score = Number.isFinite(item.quality?.score) ? Math.round(item.quality.score) + '/100' : '—';
      const info = element('span', '', [t('Quality', 'איכות') + ' ' + score, item.zone].filter(Boolean).join(' · '));
      const review = select('', reviewOptions); review.value = item.review || 'unreviewed';
      review.setAttribute('aria-label', t('Review this result', 'בדיקת תוצאה זו') + ' ' + item.timestamp);
      review.title = t('Review records feedback without changing the recognition model.', 'המשוב נשמר ללא שינוי מודל הזיהוי.');
      review.addEventListener('change', async () => {
        const value = review.value; review.disabled = true;
        try {
          await api('capture_review', {id: item.id, review: value});
          item.review = value; refresh(); requestRefresh();
        } catch (err) { review.value = item.review || 'unreviewed'; toast(err.message, 'error'); }
        finally { review.disabled = false; }
      });
      row.append(info, review); body.append(row);
    }
    function enrollmentPreview(captures) {
      enrollment = captures;
      $('enrollment-strip')?.remove();
      if (captures.length < 2) return;
      const strip = element('div', 'reference-strip'); strip.id = 'enrollment-strip';
      for (const item of captures) {
        const photo = element('img'); photo.src = apiUrl('capture', {id: item.id});
        photo.alt = item.timestamp; strip.append(photo);
      }
      $('enroll-capture-detail').after(strip);
    }
    $('enroll-dialog').addEventListener('close', () => { enrollment = []; $('enrollment-strip')?.remove(); });

    const status = select('people-status', [['', t('Any status', 'כל המצבים')], ...profileStatuses]);
    const sort = select('people-sort', [['name', t('Name', 'שם')], ['newest', t('Newest', 'חדש ביותר')],
      ['references', t('Most references', 'מספר תמונות')], ['expiry', t('Expiring first', 'לפי תוקף')]]);
    document.querySelector('.people-filters').append(field(t('Status', 'מצב'), status, 'group-filter'),
      field(t('Order', 'מיון'), sort, 'group-filter'));
    $('people-search').placeholder = t('Name or notes', 'שם או הערות');
    const peopleBar = element('div', 'gallery-page');
    const count = element('span', 'muted small'); count.dir = 'ltr'; count.setAttribute('role', 'status');
    let peopleOffset = 0;
    const back = button(t('Previous', 'הקודם'), () => { peopleOffset -= pageSize; renderPeople(); });
    const next = button(t('Next', 'הבא'), () => { peopleOffset += pageSize; renderPeople(); });
    peopleBar.append(count, back, next); $('people-grid').before(peopleBar);
    const resetPeople = () => { peopleOffset = 0; };
    for (const el of [sort, status]) el.addEventListener('change', () => { resetPeople(); renderPeople(); });
    $('people-search').addEventListener('input', resetPeople, true);
    $('people-group-filter').addEventListener('change', resetPeople, true);
    function peoplePage(results) {
      const sorted = results.filter((p) => !status.value || statusFor(p) === status.value);
      sorted.sort((a, b) => {
        if (sort.value === 'newest') return String(b.created_at || '').localeCompare(a.created_at || '');
        if (sort.value === 'references') return b.templates - a.templates;
        if (sort.value === 'expiry') return (a.valid_until || '9999').localeCompare(b.valid_until || '9999');
        return a.name.localeCompare(b.name, undefined, {numeric: true});
      });
      if (peopleOffset >= sorted.length) peopleOffset = 0;
      const page = sorted.slice(peopleOffset, peopleOffset + pageSize);
      back.disabled = !peopleOffset; next.disabled = peopleOffset + pageSize >= sorted.length;
      peopleBar.hidden = sorted.length <= pageSize;
      count.textContent = (peopleOffset + 1) + '–' + (peopleOffset + page.length) + ' / ' + sorted.length;
      return page;
    }
    function decoratePerson(heading, person) {
      const key = statusFor(person);
      const text = profileStatuses.find(([value]) => value === key)[1];
      const badge = element('span', 'gallery-person-status ' + key,
        text + (person.valid_until ? ' · ' + person.valid_until : ''));
      heading.lastElementChild.append(badge);
    }
    const enabled = input('checkbox', 'person-enabled');
    const from = input('date', 'person-from'), until = input('date', 'person-until');
    const notes = element('textarea'); notes.id = 'person-notes'; notes.maxLength = 1024; notes.rows = 2;
    const metadata = element('div', 'gallery-metadata');
    metadata.append(field(t('Recognition enabled', 'זיהוי פעיל'), enabled, 'inline-toggle'),
      field(t('Valid from · UTC', 'בתוקף מתאריך · UTC'), from),
      field(t('Valid through · UTC', 'בתוקף עד תאריך · UTC'), until),
      field(t('Private profile notes', 'הערות לפרופיל'), notes));
    metadata.addEventListener('input', () => { state.profileDirty = true; });
    $('person-detail').after(metadata);
    const color = input('color', 'group-color', {value: '#65b6ec'});
    $('group-save').before(field(t('Color', 'צבע'), color, 'field group-color-field'));
    function fillProfile(p) {
      enabled.checked = p.enabled !== false; notes.value = p.notes || '';
      from.value = p.valid_from || ''; until.value = p.valid_until || '';
    }
    function profileFields() {
      if (from.value && until.value && from.value > until.value) throw new Error('Choose a valid date range.');
      if (encoder.encode(notes.value).length > 1024) throw new Error('Shorten the notes to fit within 1024 UTF-8 bytes.');
      return {enabled: enabled.checked, notes: notes.value, valid_from: from.value, valid_until: until.value};
    }
    const newFromPhotos = button(t('Register from photos', 'רישום מתמונות'), () => photoBatch(null));
    const addMany = button(t('Add multiple', 'הוספה מרובה'), () =>
      photoBatch(state.snapshot.people.find((p) => p.id === state.personId)));
    $('manage-groups').after(newFromPhotos);
    $('person-add-photo').before(addMany);
    function photoBatch(existing) {
      const name = input('text', 'batch-person-name', {required: true, maxLength: 96, autocomplete: 'off'});
      const files = input('file', 'batch-files', {accept: 'image/jpeg,image/png,image/webp', multiple: true, required: true});
      const status = element('p', 'muted small'); status.setAttribute('role', 'status');
      const previews = element('div', 'reference-strip');
      let urls = [], started = false;
      const available = 20 - (existing?.templates ?? 0);
      if (available <= 0) { setError('person-error', 'There are no reference slots left for this profile.'); return; }
      const clear = () => { for (const url of urls) URL.revokeObjectURL(url); urls = []; previews.replaceChildren(); };
      files.addEventListener('change', () => {
        clear();
        const selected = [...files.files];
        const invalid = selected.length > available || selected.some((file) => file.size > 12 * 1024 * 1024);
        files.setCustomValidity(invalid ? 'Choose up to ' + available + ' photos, each under 12 MiB.' : '');
        if (invalid) { files.reportValidity(); return; }
        for (const file of selected) {
          if (!/^image\/(jpeg|png|webp)$/.test(file.type)) continue;
          const img = element('img'); img.alt = file.name; img.src = URL.createObjectURL(file);
          urls.push(img.src); previews.append(img);
        }
      });
      const ui = modal(existing ? existing.name : t('Register from photos', 'רישום מתמונות'),
        t('Save references', 'שמירת תמונות'), async () => {
          if (started) return false;
          let id = existing?.id;
          const display = name.value.trim();
          if (!existing && !display) throw new Error('Enter a display name.');
          const selected = [...files.files];
          if (!selected.length || selected.length > available) throw new Error('Select 1–' + available + ' photos.');
          // Stop on the first failure. A write may already have succeeded,
          // so repeating a complete batch could add duplicate references.
          started = true; let completed = 0;
          try {
            for (const file of selected) {
              status.textContent = (completed + 1) + ' / ' + selected.length + ' · ' + file.name;
              const prepared = await prepareReferencePhoto(file);
              const result = await checkedWrite('person_upload', {
                ...(id ? {person_id: id} : {name: display}), image_base64: prepared.image_base64,
              });
              if (!result.person_id || (id && result.person_id !== id)) throw new Error('Check the profile before uploading again.');
              id = result.person_id; completed++; applyPeopleMutation(result);
            }
            toast(t('Saved references', 'תמונות נשמרו') + ' · ' + completed);
          } catch (err) {
            ui.submit.hidden = true; ui.cancel.textContent = t('Close', 'סגירה');
            ui.body.querySelectorAll('input').forEach((el) => { el.hidden = true; });
            requestRefresh();
            throw new Error(completed + ' / ' + selected.length + ' confirmed. ' + err.message + ' Review the profile before trying again.');
          }
        });
      ui.dialog.addEventListener('close', clear);
      ui.body.append(element('p', '', t('Use clear photos of one person. Each accepted reference is saved immediately.',
        'בחרו תמונות ברורות של אדם אחד. כל תמונה שתאושר תישמר מיד.')));
      if (!existing) ui.body.append(field(t('Display name', 'שם לתצוגה'), name));
      ui.body.append(field(t('Photos', 'תמונות') + ' · 1–' + available, files), previews, status);
      ui.show();
    }

    $('gallery-file').accept = '.flab,.json,application/json,application/octet-stream';
    $('export-gallery').textContent = t('Encrypted backup', 'גיבוי מוצפן');
    $('import-gallery').textContent = t('Restore', 'שחזור');
    async function openBackup(file = null) {
      try {
        const restoring = !!file;
        const encrypted = !restoring || hasHeader(new Uint8Array(await file.slice(0, magic.length).arrayBuffer()));
        if (encrypted && !window.crypto?.subtle) throw new Error('Open the camera over HTTPS to use encrypted backups.');
        const password = input('password', 'gallery-passphrase', {minLength: 12, maxLength: 256, required: true, autocomplete: 'off'});
        const repeat = input('password', 'gallery-repeat', {minLength: 12, maxLength: 256, required: true, autocomplete: 'off'});
        const mode = select('gallery-import-mode', [['merge', t('Merge new people', 'מיזוג אנשים חדשים')],
          ['replace', t('Replace entire gallery', 'החלפת כל הגלריה')]]);
        const ui = modal(restoring ? t('Restore gallery', 'שחזור גלריה') : t('Encrypted backup', 'גיבוי מוצפן'),
          restoring ? t('Preview changes', 'תצוגה מקדימה') : t('Save backup', 'שמירת גיבוי'), async () => {
            if (!restoring) {
              if (password.value !== repeat.value) throw new Error('Passphrases do not match.');
              const gallery = await api('gallery_export');
              downloadBlob(await sealGallery(gallery, password.value), 'face-lab-' + dateStamp() + '.flab');
              toast(t('Encrypted backup created.', 'נוצר גיבוי מוצפן.')); return;
            }
            const gallery = await readGallery(file, password.value);
            const payload = {gallery, mode: mode.value};
            // A stale GUI pointed at v0.3 must never submit a preview.
            // That endpoint ignored dry_run and would replace the gallery.
            if ((await api('state')).version !== '0.4.1') {
              throw new Error('This application and the camera version differ. Refresh before restoring.');
            }
            const preview = await api('gallery_import', {...payload, dry_run: true});
            if (preview.dry_run !== true || ![preview.added, preview.skipped, preview.total].every(Number.isSafeInteger)) {
              throw new Error('No import preview received. Check the running application version.');
            }
            const replacing = mode.value === 'replace';
            const tally = t('Added', 'חדשים') + ' ' + preview.added + ' · ' + t('Skipped', 'דילוגים') + ' ' + preview.skipped +
              ' · ' + t('Total people', 'סך אנשים') + ' ' + preview.total + '. ';
            const explanation = replacing ?
              t('All current people and references will be replaced. Make a backup before continuing.',
                'כל האנשים ותמונותיהם יוחלפו. מומלץ לגבות את הנתונים הקיימים תחילה.') :
              t('Existing names and IDs are skipped.', 'שמות ומזהים קיימים לא יוחלפו.');
            const label = replacing ? t('Replace gallery', 'החלפת גלריה') : t('Merge', 'מיזוג');
            if (!await ask(t('Review changes', 'סקירת שינויים'), tally + explanation, label)) return false;
            const result = await api('gallery_import', {...payload, dry_run: false});
            applyPeopleMutation(result); requestRefresh(); toast(t('Gallery restored.', 'הגלריה שוחזרה.'));
          });
        if (restoring) {
          ui.body.append(element('p', '', file.name), field(t('Restore mode', 'אופן שחזור'), mode));
          if (!encrypted) ui.body.append(element('p', '', t('This is a legacy unencrypted backup. Use files from trusted sources only.',
            'קובץ גיבוי ישן שאינו מוצפן. השתמשו רק בקובץ ממקור מהימן.')));
        } else {
          ui.body.append(element('p', '', t('People, groups, references and profile notes will be encrypted in this browser. Keep your passphrase safe. It cannot be recovered.',
            'האנשים, הקבוצות, התמונות וההערות יוצפנו בדפדפן. יש לשמור את הסיסמה במקום בטוח. אין אפשרות לשחזר אותה.')));
        }
        if (encrypted) ui.body.append(field(t('Passphrase · at least 12 characters', 'סיסמה · 12 תווים לפחות'), password));
        if (!restoring) ui.body.append(field(t('Repeat passphrase', 'אימות סיסמה'), repeat));
        ui.show();
      } catch (error) { toast(error.message, 'error'); }
    }

    const isPrivate = () => document.documentElement.classList.contains('private-mode');
    function syncOptions(snapshot) {
      const groups = snapshot.groups || [], people = snapshot.people;
      const key = JSON.stringify([...people, ...groups].map(({id, name}) => [id, name]));
      if (key === lastOptions) return;
      lastOptions = key;
      for (const [el, items] of [[group, groups], [person, people]]) {
        const current = el.value;
        el.replaceChildren(new Option(t('All', 'הכול'), ''),
          ...items.map((item) => new Option(item.name, item.id)));
        if (items.some((item) => item.id === current)) el.value = current;
      }
    }
    function historyMarker(snapshot) {
      return [snapshot?.captures?.[0]?.id || '', snapshot?.status?.captures_count ?? snapshot?.captures?.length ?? 0].join('/');
    }
    function onSnapshot(snapshot) {
      if (isPrivate()) return;
      if (document.documentElement.lang === 'he' && lab.bytes) {
        const status = snapshot.status;
        $('capture-storage').textContent = (status.captures_count ?? snapshot.captures.length) +
          ' תמונות · ' + lab.bytes(status.storage_bytes) + ' / ' + lab.bytes(status.storage_limit_bytes) +
          ' · עד ' + snapshot.settings.retention_days + ' ימים';
        const policy = status.capture_policy;
        if (policy) $('capture-policy-summary').textContent = 'מאז ההפעלה נשמרו ' + policy.saved +
          ' תמונות, נפסלו ' + policy.quality_rejected + ' עקב איכות נמוכה וסוננו ' +
          policy.duplicates_suppressed + ' כפילויות.';
      }
      onlineButton(newFromPhotos); syncOptions(snapshot);
      if (state.view !== 'captures') return;
      if (!state.historyPage && !loading) search();
      else if (!loading && historyMarker(snapshot) !== latest) {
        if (!snapshot.captures.length) {
          state.selected.clear(); selection.clear(); lab.updateSelection();
          if (state.historyPage.length) loadPage(0); else latest = historyMarker(snapshot);
        } else reload.textContent = t('History changed · refresh', 'ההיסטוריה השתנתה · רענון');
      }
    }
    document.addEventListener('facelab:snapshot', (event) => onSnapshot(event.detail));
    document.addEventListener('facelab:view', (event) => {
      if (event.detail === 'captures' && !isPrivate()) loadPage(offset);
    });
    document.addEventListener('facelab:privacy', (event) => {
      if (event.detail) {
        generation++; loading = false; state.historyPage = null; selection.clear(); state.selected.clear();
        lab.updateSelection();
      } else if (state.snapshot) onSnapshot(state.snapshot);
    });
    state.gallery = {
      t, peoplePage, decoratePerson, fillProfile, profileFields, checkedWrite, openBackup,
      decorateCapture, enrollmentPreview, refresh,
      select(item, checked) {
        const key = String(item.id); if (checked) selection.set(key, item); else selection.delete(key);
      },
      pruneSelection() { for (const key of selection.keys()) if (!state.selected.has(key)) selection.delete(key); },
      findCapture(id) {
        return selection.get(String(id)) ?? enrollment.find((item) => String(item.id) === String(id)) ??
          state.historyPage?.find((item) => String(item.id) === String(id));
      },
    };
    syncControls(); onlineButton(newFromPhotos);
  };
})();
