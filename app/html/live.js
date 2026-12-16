'use strict';

(() => {
  // BEGIN LIVE HELPERS
  // Parameter names differ between AXIS OS generations. Never borrow a
  // resolution from another video channel, a sensor mode or a different codec.
  const pixels = (value) => value.split('x').reduce((product, n) => product * Number(n), 1);
  function readResolutions(text) {
    const properties = new Map();
    for (const line of text.split(/\r?\n/)) {
      const match = /^(?:root\.)?Properties\.Image\.((?:I0\.)?(?:(?:JPEG|H264)\.)?Resolutions?)\s*=(.*)$/i.exec(line.trim());
      if (!match) continue;
      const sizes = new Set();
      for (const item of match[2].toLowerCase().split(',')) {
        const value = item.trim();
        if (!/^[1-9]\d{1,3}x[1-9]\d{1,3}$/.test(value)) continue;
        const [w, h] = value.split('x').map(Number);
        if (Math.max(w, h) <= 4096 && Math.min(w, h) <= 3072) sizes.add(value);
      }
      if (sizes.size) properties.set(match[1].toLowerCase().replace(/s$/, ''), [...sizes].sort((a, b) => pixels(b) - pixels(a)).slice(0, 128));
    }
    const sizesFor = (codec) => properties.get('i0.' + codec + '.resolution') || properties.get('i0.resolution') ||
      properties.get(codec + '.resolution') || properties.get('resolution') || [];
    return {h264: sizesFor('h264'), jpeg: sizesFor('jpeg')};
  }

  // Explicit choices stay at the requested size. Only Auto can step down,
  // and every fallback size appears alongside the decoded dimensions.
  function planVideo(mode, selection, capabilities) {
    const jpegOnly = mode === 'mjpeg';
    const sizes = jpegOnly ? capabilities.jpeg : capabilities.h264;
    const automatic = selection === 'auto';
    const resolution = automatic ? (sizes[0] || '1920x1080') : selection;
    const alternatives = [];
    const allowJpeg = (size) => !capabilities.jpeg.length || capabilities.jpeg.includes(size);
    if (!jpegOnly && allowJpeg(resolution)) alternatives.push({transport: 'mjpeg', resolution});
    if (automatic) {
      const shorter = (values, max) => values.find((size) => pixels(size) < pixels(resolution) && pixels(size) <= max);
      const add = (transport, size) => {
        if (size && !alternatives.some((item) => item.transport === transport && item.resolution === size))
          alternatives.push({transport, resolution: size});
      };
      for (const ceiling of [1920 * 1080, 1280 * 720]) {
        const target = shorter(sizes.length ? sizes : ['1280x720'], ceiling);
        if (!jpegOnly) add('h264', target);
        add('mjpeg', capabilities.jpeg.length ? shorter(capabilities.jpeg, ceiling) : target);
      }
    }
    return {resolution, alternatives};
  }

  function drawnZone(start, end) {
    const unit = (value) => Math.max(0, Math.min(10000, Math.round(value * 10000)));
    const x1 = unit(start.x), x2 = unit(end.x), y1 = unit(start.y), y2 = unit(end.y);
    return {x: Math.min(x1, x2) / 10000, y: Math.min(y1, y2) / 10000,
      w: Math.abs(x1 - x2) / 10000, h: Math.abs(y1 - y2) / 10000};
  }
  // END LIVE HELPERS

  const t = (en, he) => document.documentElement.lang === 'he' ? he : en;
  const privateMode = () => document.documentElement.classList.contains('private-mode');
  const element = (tag, className, text) => {
    const el = document.createElement(tag);
    if (className) el.className = className;
    if (text !== undefined) el.textContent = text;
    return el;
  };
  function button(text, action, className = 'button secondary') {
    const control = element('button', className, text);
    control.type = 'button'; control.addEventListener('click', action);
    return control;
  }
  function field(parent, title, control) {
    const label = element('label', 'field');
    label.append(element('span', '', title), control); parent.append(label); return label;
  }

  async function cameraCapabilities() {
    const controller = new AbortController();
    const deadline = setTimeout(() => controller.abort(), 3500);
    const read = async (group) => {
      const url = new URL('/axis-cgi/param.cgi', location.origin);
      url.searchParams.set('action', 'list'); url.searchParams.set('group', group);
      const response = await fetch(url, {signal: controller.signal, credentials: 'same-origin', mode: 'same-origin', cache: 'no-store', redirect: 'error'});
      if (response.status === 401 || response.status === 403) throw new Error('Access denied');
      if (!response.ok || Number(response.headers.get('Content-Length')) > 524288) return '';
      const text = await response.text();
      return text.length <= 524288 ? text : '';
    };
    let text = '';
    try {
      text = await read('Properties.Image.I0');
      const first = readResolutions(text);
      if (!first.h264.length || !first.jpeg.length) text += '\n' + await read('Properties.Image');
    } catch (_) {
      // Manual trials remain available when the operator can stream video
      // but the parameter API is unavailable. They are labelled unverified.
    } finally { clearTimeout(deadline); }
    return readResolutions(text);
  }

  function setupCapabilities({$, state, syncPreview}) {
    const mode = $('preview-mode'), quality = $('preview-resolution');
    const fps = element('select'); fps.id = 'preview-fps';
    for (const value of [0, 60, 50, 30, 25, 15, 10, 5, 1]) fps.add(new Option(value ? String(value) : t('Max', 'מקסימום'), String(value)));
    fps.value = '25';
    const fpsLabel = element('label');
    fpsLabel.append(element('span', '', t('Video FPS', 'קצב וידאו')), fps);
    $('preview-reconnect').before(fpsLabel);
    const source = element('span', 'lab-source');
    $('preview-detail').after(source);
    let caps = {h264: [], jpeg: []};
    state.previewPlan = () => planVideo(mode.value, quality.value, caps);
    const populate = () => {
      const previous = quality.value;
      const sizes = mode.value === 'mjpeg' ? caps.jpeg : caps.h264;
      const label = (size) => '\u2066' + size.replace('x', ' × ') + (size === '3840x2160' ? ' · 4K UHD' : '') + '\u2069';
      const automatic = sizes.length ? t('Max · ', 'מרבי · ') + label(sizes[0]) : t('Auto · unverified', 'אוטומטי · ללא אימות');
      quality.replaceChildren(new Option(automatic, 'auto'));
      for (const size of sizes.length ? sizes : ['3840x2160', '2560x1440', '1920x1080', '1280x720']) {
        quality.add(new Option((sizes.length ? '' : t('Try ', 'ניסיון ')) + label(size), size));
      }
      if ([...quality.options].some((opt) => opt.value === previous)) quality.value = previous;
      quality.disabled = mode.value === 'analysis';
    };
    const discover = async () => {
      if (state.previewDiscovering) return;
      state.previewDiscovering = true; quality.disabled = true;
      caps = await cameraCapabilities();
      state.previewDiscovering = false; populate();
      if (mode.value !== 'analysis') syncPreview();
    };
    // Run before the app's mode-change handler opens the replacement stream.
    mode.addEventListener('change', () => { if (!state.previewDiscovering) populate(); }, true);
    $('preview-reconnect').addEventListener('click', () => { if (mode.value !== 'analysis') discover(); }, true);
    fps.addEventListener('change', () => syncPreview(true));
    document.addEventListener('facelab:snapshot', ({detail}) => {
      const {width, height} = detail.camera || {};
      const perf = detail.status.performance || {};
      const sizes = Array.isArray(perf.capture_resolutions) ? perf.capture_resolutions : [];
      const choices = $('setting-capture_resolution');
      if (choices) for (const option of choices.options) {
        option.disabled = !!sizes.length && option.value !== 'auto' && !sizes.includes(option.value);
      }
      const note = [];
      if (detail.status.running && width && height) note.push(t('Face source ', 'מקור הפנים ') + '\u2066' + width + ' × ' + height + (width === 3840 && height === 2160 ? ' · 4K UHD' : '') + '\u2069');
      if (perf.motion_paused) note.push(t('Waiting for camera movement to stop', 'ממתין לסיום תנועת המצלמה'));
      if (perf.capture_note) note.push(perf.capture_note);
      source.textContent = note.join(' · ');
    });
    discover();
  }

  function setupViewer({$, state, toast, downloadBlob, requestRefresh, api}) {
    const stage = $('video-stage');
    const screen = element('div', 'lab-screen');
    const viewport = element('div', 'lab-viewport');
    const controls = element('div', 'lab-tools');
    stage.before(screen); screen.append(viewport, controls); viewport.append(stage);
    const video = $('native-video'), image = $('live-image'), boxes = $('face-overlays');
    let scale = 1, x = 0, y = 0, drag = null;
    const zoom = element('input'); zoom.type = 'range'; zoom.min = '1'; zoom.max = '8'; zoom.step = '0.25'; zoom.value = '1';
    zoom.setAttribute('aria-label', t('Digital zoom · drag video to pan', 'זום דיגיטלי · גרירה להזזה'));
    const reset = button('1×', () => { zoom.value = '1'; renderZoom(); }, 'lab-zoom-reset');
    reset.title = t('Reset digital zoom', 'איפוס זום דיגיטלי');
    const renderZoom = () => {
      const previous = scale;
      scale = Number(zoom.value); reset.textContent = scale + '×';
      const limit = (scale - 1) / 2;
      const bound = (offset) => Math.max(-limit, Math.min(limit, offset * scale / previous));
      x = bound(x); y = bound(y);
      stage.classList.toggle('lab-zoomed', scale > 1);
      for (const target of [video, image, boxes]) target.style.transform = scale === 1 ? '' :
        'translate(' + (x * 100) + '%, ' + (y * 100) + '%) scale(' + scale + ')';
    };
    zoom.addEventListener('input', renderZoom);
    const zoomControls = element('div', 'lab-zoom'); zoomControls.dir = 'ltr';
    zoomControls.append(zoom, reset); controls.append(zoomControls);
    stage.addEventListener('pointerdown', (e) => {
      if (scale === 1 || drag || e.button !== 0) return;
      e.preventDefault(); stage.setPointerCapture(e.pointerId);
      drag = {pointer: e.pointerId, x, y, left: e.clientX, top: e.clientY};
    });
    stage.addEventListener('pointermove', (e) => {
      if (drag?.pointer !== e.pointerId) return;
      x = drag.x + (e.clientX - drag.left) / stage.clientWidth;
      y = drag.y + (e.clientY - drag.top) / stage.clientHeight;
      renderZoom();
    });
    stage.addEventListener('lostpointercapture', () => { drag = null; });
    for (const key of ['preview-resolution', 'preview-mode', 'pause-preview']) $(key).addEventListener('change', () => reset.click());

    const toggle = element('input'); toggle.type = 'checkbox'; toggle.disabled = true;
    const label = element('label', 'inline-toggle lab-toggle'), caption = element('span');
    label.append(toggle, caption); controls.append(label);
    let saving = false, analysisBoxes = true;
    function renderToggle() {
      const analysis = $('preview-mode').value === 'analysis';
      toggle.checked = analysis ? analysisBoxes : !!state.snapshot?.settings.camera_overlay;
      toggle.disabled = saving || (!analysis && (!state.connected || typeof state.snapshot?.settings.camera_overlay !== 'boolean'));
      caption.textContent = analysis ? t('Frame boxes', 'מסגרות בתמונה') : t('Camera boxes', 'מסגרות במצלמה');
      label.title = analysis ? t('Only in this preview', 'בתצוגה בלבד') :
        t('Applies to camera streams for all viewers', 'חל על שידורי המצלמה לכל הצופים');
    }
    toggle.addEventListener('change', async () => {
      if ($('preview-mode').value === 'analysis') { analysisBoxes = toggle.checked; boxes.hidden = !analysisBoxes; return; }
      const camera_overlay = toggle.checked;
      saving = true; toggle.disabled = true;
      try {
        await api('settings', {camera_overlay});
        if (state.snapshot) state.snapshot.settings.camera_overlay = camera_overlay;
        toast(t('Camera overlay updated for all streams.', 'תצוגת המסגרות עודכנה לכל שידורי המצלמה.'));
        requestRefresh();
      } catch (error) { toast(error.message, 'error'); }
      finally { saving = false; renderToggle(); }
    });
    $('preview-mode').addEventListener('change', renderToggle);
    document.addEventListener('facelab:snapshot', () => { if (!saving) renderToggle(); });
    renderToggle();

    let encoding = false;
    const refreshSnapshot = () => { save.disabled = encoding || privateMode() || !$('video-empty').hidden || $('pause-preview').checked; };
    const save = button(t('Snapshot', 'צילום'), () => {
      if (privateMode() || !$('video-empty').hidden || $('pause-preview').checked) return;
      const target = video.hidden ? image : video;
      const width = target.videoWidth || target.naturalWidth, height = target.videoHeight || target.naturalHeight;
      if (!width || !height || target.hidden || width * height > 4096 * 3072) return toast(t('No decoded frame yet.', 'טרם התקבלה תמונה.'), 'error');
      const canvas = element('canvas'); canvas.width = width; canvas.height = height;
      encoding = true; refreshSnapshot();
      try {
        canvas.getContext('2d').drawImage(target, 0, 0);
        canvas.toBlob((blob) => {
          encoding = false; refreshSnapshot();
          if (privateMode() || state.view !== 'live') return;
          if (blob) downloadBlob(blob, 'camera-' + width + 'x' + height + '-' + Date.now() + '.jpg');
          else toast(t('Could not encode snapshot.', 'לא ניתן לשמור את התמונה.'), 'error');
        }, 'image/jpeg', 0.95);
      } catch (_) {
        encoding = false; refreshSnapshot();
        toast(t('Wait for a decoded frame.', 'יש להמתין לתמונה.'), 'error');
      }
    });
    save.title = t('Save the full decoded frame before digital zoom', 'שמירת התמונה המלאה לפני הזום הדיגיטלי');
    save.id = 'preview-snapshot'; controls.append(save);
    new MutationObserver(refreshSnapshot).observe($('video-empty'), {attributes: true, attributeFilter: ['hidden']});
    refreshSnapshot();

    // Camera settings often embed ACAP pages without iframe fullscreen
    // permission. Preserve the same media connection in a page-filling view.
    const native = !!(document.fullscreenEnabled && screen.requestFullscreen);
    const expanded = () => document.fullscreenElement === screen || screen.classList.contains('lab-expanded');
    const full = button('', async () => {
      if (screen.classList.contains('lab-expanded')) return expand(false);
      if (!native) return expand(true);
      try {
        if (document.fullscreenElement === screen) await document.exitFullscreen();
        else await screen.requestFullscreen();
      } catch (_) { if (!privateMode() && state.view === 'live') expand(true); }
    });
    full.id = 'preview-fullscreen'; controls.append(full);
    function expand(enabled) {
      document.body.classList.toggle('lab-expanded-page', enabled);
      screen.classList.toggle('lab-expanded', enabled);
      syncFullscreen();
    }
    function fitFullscreen() {
      if (!expanded()) { stage.style.width = ''; return; }
      const [w, h] = stage.style.aspectRatio.split('/').map(Number);
      const ratio = w && h ? w / h : 16 / 9;
      stage.style.width = Math.min(viewport.clientWidth, viewport.clientHeight * ratio) + 'px';
    }
    function syncFullscreen() {
      full.textContent = expanded() ? t('Exit fullscreen', 'יציאה ממסך מלא') : native ? t('Fullscreen', 'מסך מלא') : t('Expand', 'הגדלה');
      full.setAttribute('aria-pressed', String(expanded()));
      fitFullscreen();
    }
    const observer = new ResizeObserver(fitFullscreen);
    observer.observe(viewport); observer.observe(stage);
    document.addEventListener('fullscreenchange', syncFullscreen);
    document.addEventListener('keydown', (e) => {
      if (e.key === 'Escape' && screen.classList.contains('lab-expanded')) expand(false);
    });
    syncFullscreen();
    const leave = () => {
      if (document.fullscreenElement === screen) document.exitFullscreen().catch(() => {});
      if (screen.classList.contains('lab-expanded')) expand(false);
      reset.click();
    };
    document.addEventListener('facelab:view', ({detail}) => { if (detail !== 'live') leave(); });
    document.addEventListener('facelab:privacy', ({detail}) => { if (detail) leave(); });
    return controls;
  }

  function setupZones({state, api, apiUrl, toast, requestRefresh}, controls) {
    const dialog = element('dialog', 'app-dialog lab-zones not-private');
    dialog.id = 'zone-editor'; document.body.append(dialog);
    const heading = element('div', 'dialog-heading');
    const title = element('h2', '', t('Analysis zones', 'אזורי ניתוח'));
    title.id = 'zone-heading'; dialog.setAttribute('aria-labelledby', title.id);
    const form = element('form'), body = element('div', 'dialog-body'), actions = element('div', 'dialog-actions');
    const media = element('div', 'lab-zone-image');
    const background = element('img'); background.alt = ''; background.draggable = false;
    const rectangles = element('div', 'lab-rectangles'); rectangles.setAttribute('aria-hidden', 'true');
    const progress = element('p', 'lab-zone-note'); progress.setAttribute('role', 'status');
    media.append(background, rectangles);
    const rows = element('div', 'lab-zone-list');
    const error = element('div', 'form-error'); error.hidden = true; error.setAttribute('role', 'alert');
    const info = element('p', 'lab-zone-info', t(
      'Drag across the analyzed image to add a rectangle, or use Add zone and enter percentages. Face centers must be inside an included zone if any exist. Any overlap with an excluded zone blocks the face. Zones filter analytics only. Use camera privacy masks to hide video.',
      'גררו על התמונה ליצירת מלבן או הוסיפו אזור לפי אחוזים. אם הוגדר אזור הכללה, מרכז הפנים חייב להיות בתוך אזור הכללה. כל חפיפה עם אזור החרגה מונעת את הזיהוי. האזורים מסננים את הניתוח בלבד. להסתרת חלק מהווידאו השתמשו במסכות פרטיות במצלמה.'
    ));
    const close = button(t('Cancel', 'ביטול'), () => dialog.close());
    const submit = element('button', 'button primary', t('Save zones', 'שמירת אזורים')); submit.type = 'submit';
    const add = button(t('Add zone', 'הוספת אזור'), () => appendZone({x: 0.25, y: 0.25, w: 0.5, h: 0.5}, true));
    const tag = element('span', 'muted small'); tag.dir = 'ltr';
    const refresh = button(t('Refresh frame', 'רענון תמונה'), () => fetchFrame());
    heading.append(title, refresh); body.append(info, media, progress, rows, error);
    actions.append(tag, add, close, submit); form.append(heading, body, actions); dialog.append(form);
    const open = button(t('Zones', 'אזורים'), () => {
      if (privateMode() || !state.connected || dialog.open) return;
      error.hidden = true;
      rows.replaceChildren(); rectangles.replaceChildren();
      initial = JSON.stringify(state.snapshot.settings.zones);
      for (const zone of state.snapshot.settings.zones) appendZone(zone);
      count(); dialog.showModal(); fetchFrame();
    });
    open.id = 'preview-zones'; open.disabled = true;
    controls.insertBefore(open, controls.querySelector('#preview-fullscreen'));
    document.addEventListener('facelab:snapshot', ({detail}) => {
      open.disabled = !Array.isArray(detail.settings.zones);
      open.textContent = t('Zones', 'אזורים') + (detail.settings.zones?.length ? ' · ' + detail.settings.zones.length : '');
    });

    let initial = '', busy = false, frameRequest = null, url = '', draft = null;
    function discardImage() {
      if (frameRequest) frameRequest.abort();
      frameRequest = null;
      background.removeAttribute('src');
      if (url) URL.revokeObjectURL(url);
      url = '';
    }
    function leave() { if (dialog.open) dialog.close(); }
    dialog.addEventListener('cancel', (e) => { if (busy) e.preventDefault(); });
    dialog.addEventListener('close', () => {
      discardImage(); rows.replaceChildren(); rectangles.replaceChildren(); draft = null;
    });
    document.addEventListener('facelab:privacy', ({detail}) => { if (detail) leave(); });
    document.addEventListener('facelab:view', ({detail}) => { if (detail !== 'live') leave(); });
    window.addEventListener('pagehide', leave);

    // Freeze an actual analysis frame. A native stream can differ in both
    // aspect and field of view. Never draw coordinates against that stream.
    async function fetchFrame() {
      if (privateMode() || !dialog.open) return;
      discardImage();
      const controller = new AbortController(); frameRequest = controller;
      const timeout = setTimeout(() => controller.abort(), 7000);
      media.hidden = true;
      progress.textContent = t('Reading an analyzed frame…', 'קבלת תמונה מנותחת…');
      try {
        let status = state.snapshot.status;
        // The first request may only start the on-demand JPEG encoder.
        for (let attempt = 0; attempt < 8; attempt++) {
          if (!status?.running || !status.frame_seq || controller.signal.aborted) break;
          const preview = status.preview;
          const seq = preview?.frame_seq && preview.frame_age_seconds < 5 ? preview.frame_seq : status.frame_seq;
          const response = await fetch(apiUrl('frame', {seq}), {
            credentials: 'same-origin', mode: 'same-origin', cache: 'no-store', redirect: 'error', signal: controller.signal
          });
          if ([404, 202, 204].includes(response.status) && attempt < 7) {
            await new Promise((resolve) => setTimeout(resolve, Math.min(750, 200 * (attempt + 1))));
            if (controller.signal.aborted || !dialog.open || privateMode()) return;
            const latest = await fetch(apiUrl('state'), {
              credentials: 'same-origin', mode: 'same-origin', cache: 'no-store', redirect: 'error', signal: controller.signal
            });
            if (!latest.ok) break;
            status = (await latest.json()).status;
            continue;
          }
          if (!response.ok || !/^image\/jpeg\b/i.test(response.headers.get('Content-Type') || '')) break;
          const blob = await response.blob();
          if (frameRequest !== controller || !dialog.open || privateMode()) return;
          url = URL.createObjectURL(blob); background.src = url; await background.decode();
          if (frameRequest !== controller || !dialog.open || privateMode()) return;
          media.hidden = false;
          progress.textContent = t('Frozen analysis frame ', 'תמונת ניתוח קפואה ') + '#' + seq;
          return;
        }
        throw new Error('Frame unavailable');
      } catch (_) {
        if (frameRequest === controller) progress.textContent = t(
          'Frame unavailable. Refresh when analysis is running, or edit zones by percentage.',
          'אין תמונה זמינה. רעננו כשהניתוח פעיל או ערכו אזורים לפי אחוזים.'
        );
      } finally { clearTimeout(timeout); }
    }

    function count() {
      tag.textContent = rows.childElementCount + ' / 16';
      add.disabled = busy || rows.childElementCount >= 16;
    }
    function position(rect, zone) {
      rect.style.left = zone.x * 100 + '%'; rect.style.top = zone.y * 100 + '%';
      rect.style.width = zone.w * 100 + '%'; rect.style.height = zone.h * 100 + '%';
    }
    function appendZone(area, focus = false) {
      if (busy || rows.childElementCount >= 16) return;
      const row = element('fieldset', 'lab-zone-row');
      const name = element('input'); name.name = 'name'; name.required = true; name.maxLength = 48;
      const taken = new Set([...rows.querySelectorAll('input[name="name"]')].map((input) => input.value));
      let i = 1;
      while (taken.has(t('Zone ', 'אזור ') + i)) i++;
      name.value = area.name || t('Zone ', 'אזור ') + i;
      field(row, t('Name', 'שם'), name);
      const mode = element('select'); mode.name = 'mode';
      mode.add(new Option(t('Include', 'הכללה'), 'include')); mode.add(new Option(t('Exclude', 'החרגה'), 'exclude'));
      mode.value = area.mode || 'include'; field(row, t('Filter', 'סינון'), mode);
      const rect = element('div', 'lab-zone'); rectangles.append(rect);
      const numbers = {};
      for (const [key, label] of [
        ['min_face_pixels', t('Min face · px', 'מינימום בפיקסלים')],
        ['x', 'X %'], ['y', 'Y %'], ['w', t('Width %', 'רוחב %')], ['h', t('Height %', 'גובה %')]
      ]) {
        const input = element('input'); input.type = 'number'; input.name = key; input.required = true;
        const minFace = key === 'min_face_pixels';
        input.min = key === 'w' || key === 'h' ? '0.01' : '0';
        input.step = minFace ? '1' : '0.01';
        input.max = minFace ? '2048' : '100';
        input.value = String(minFace ? area[key] || 0 : Math.round(area[key] * 10000) / 100);
        field(row, label, input); numbers[key] = input;
      }
      const zone = () => ({name: name.value.trim(), mode: mode.value, min_face_pixels: numbers.min_face_pixels.valueAsNumber,
        x: numbers.x.valueAsNumber / 100, y: numbers.y.valueAsNumber / 100,
        w: numbers.w.valueAsNumber / 100, h: numbers.h.valueAsNumber / 100});
      const render = () => {
        const value = zone();
        rect.classList.toggle('excluded', value.mode === 'exclude'); rect.textContent = value.name;
        position(rect, value);
        name.setCustomValidity(value.name && new TextEncoder().encode(value.name).length <= 48 ?
          '' : t('Use 1–48 UTF-8 bytes.', 'הזינו 1 עד 48 בתים בקידוד UTF-8.'));
        numbers.w.setCustomValidity(value.x + value.w > 1.0000001 ? t('Width extends outside the frame.', 'הרוחב חורג מגבולות התמונה.') : '');
        numbers.h.setCustomValidity(value.y + value.h > 1.0000001 ? t('Height extends outside the frame.', 'הגובה חורג מגבולות התמונה.') : '');
        numbers.min_face_pixels.disabled = value.mode === 'exclude';
      };
      row.zoneValue = zone;
      row.addEventListener('input', render);
      row.addEventListener('focusin', () => rect.classList.add('active'));
      row.addEventListener('focusout', () => rect.classList.remove('active'));
      const remove = button('×', () => { row.remove(); rect.remove(); count(); }, 'icon-button');
      remove.setAttribute('aria-label', t('Remove zone', 'הסרת אזור'));
      row.append(remove); rows.append(row); render(); count();
      if (focus) { name.focus(); name.select(); }
    }
    const point = (event) => {
      const bounds = media.getBoundingClientRect();
      return {x: (event.clientX - bounds.left) / bounds.width, y: (event.clientY - bounds.top) / bounds.height};
    };
    media.addEventListener('pointerdown', (e) => {
      if (busy || draft || e.button !== 0 || rows.childElementCount >= 16) return;
      e.preventDefault(); media.setPointerCapture(e.pointerId);
      draft = {pointer: e.pointerId, start: point(e), rect: element('div', 'lab-zone active')};
      rectangles.append(draft.rect);
    });
    media.addEventListener('pointermove', (e) => {
      if (draft?.pointer === e.pointerId) position(draft.rect, drawnZone(draft.start, point(e)));
    });
    media.addEventListener('pointerup', (e) => {
      if (draft?.pointer !== e.pointerId) return;
      const zone = drawnZone(draft.start, point(e));
      if (zone.w >= 0.005 && zone.h >= 0.005) appendZone(zone);
    });
    media.addEventListener('lostpointercapture', () => { draft?.rect.remove(); draft = null; });
    form.addEventListener('submit', async (e) => {
      e.preventDefault();
      if (busy || privateMode() || !form.reportValidity()) return;
      const zones = [...rows.children].map((row) => row.zoneValue());
      error.hidden = true;
      try {
        if (JSON.stringify(state.snapshot.settings.zones) !== initial)
          throw new Error(t('Zones changed on the camera. Reopen this dialog to review.', 'האזורים השתנו במצלמה. פתחו את החלון מחדש.'));
        if (new Set(zones.map((z) => z.name)).size !== zones.length)
          throw new Error(t('Give each zone a unique name.', 'לכל אזור דרוש שם ייחודי.'));
        busy = true; submit.disabled = close.disabled = add.disabled = true;
        for (const row of rows.children) row.disabled = true;
        await api('settings', {zones});
        state.snapshot.settings.zones = zones;
        leave(); requestRefresh(); toast(t('Analysis zones saved.', 'אזורי הניתוח נשמרו.'));
      } catch (reason) { error.hidden = false; error.textContent = reason.message; }
      finally {
        busy = false; submit.disabled = close.disabled = false;
        for (const row of rows.children) row.disabled = false;
        count();
      }
    });
  }

  window.initLabLive = (lab) => {
    setupCapabilities(lab);
    setupZones(lab, setupViewer(lab));
    document.addEventListener('facelab:privacy', () => lab.syncPreview(true));
  };
})();
