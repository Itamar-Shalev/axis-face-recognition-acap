'use strict';

// All data stays on this camera unless an operator exports it or configures
// an integration. There are no external scripts, fonts, analytics or demo data.
(() => {
  const $ = (id) => document.getElementById(id);
  const state = {
    snapshot: null, connected: false, failures: 0, pollTimer: null,
    polling: false, repoll: false, view: 'live', captureFilter: 'all',
    selected: new Set(), enrollIds: [], personId: null, settingsDirty: false,
    savedSettings: {}, frameLoading: false, requestedFrame: null,
    displayedSeq: null, frameUrl: null, frameGeneration: 0, lastFrameReceived: 0,
    lastReceived: 0, renderKeys: {}, confirmAction: null,
    mqtt: {working: false, connection: null, clientState: null, clientCheckedAt: null, config: null, configCheckedAt: null, clientVersion: null, eventVersion: null, error: ''},
  };
  const titles = {live: 'Live overview', captures: 'Face captures', people: 'Registered people', events: 'Recognition events', settings: 'Settings'};
  const fieldDefinitions = [
    ['recognition-fields', 'detection_threshold', 'Minimum detection score', 'number', 0.5, 0.99, 0.01, 'A detector score from 0 to 1. Only scores at or above this value are considered.'],
    ['recognition-fields', 'match_threshold', 'Minimum similarity', 'number', 0.1, 0.99, 0.01, 'Cosine similarity required for a known identity. For example, 0.50 is displayed as a 50% similarity score; it is not a probability.'],
    ['recognition-fields', 'match_margin', 'Separation from next person', 'number', 0, 0.5, 0.01, 'Minimum difference between the best and second-best identity scores.'],
    ['recognition-fields', 'confirm_frames', 'Confirming observations', 'number', 1, 10, 1, 'Consecutive qualifying observations needed before accepting an identity.'],
    ['recognition-fields', 'min_face_pixels', 'Minimum face size', 'number', 40, 400, 1, 'Minimum face size in analysis-image pixels. Small faces lose useful detail.'],
    ['recognition-fields', 'min_eye_distance', 'Minimum eye spacing', 'number', 8, 160, 1, 'Minimum distance between detected eyes in analysis-image pixels.'],
    ['recognition-fields', 'min_blur', 'Minimum sharpness', 'number', 0, 1000, 1, 'Laplacian variance on a normalized 128 px grayscale face. Higher is sharper; this value is not a percentage.'],
    ['retention-fields', 'capture_interval_seconds', 'Capture interval per track', 'number', 2, 3600, 1, 'Minimum seconds between saved captures of the same tracked face.'],
    ['retention-fields', 'retention_days', 'Keep capture history for', 'number', 1, 90, 1, 'Maximum age in days. The oldest captures may be removed sooner when a capacity limit is reached.'],
    ['retention-fields', 'max_captures', 'Maximum saved captures', 'number', 50, 10000, 1, 'Oldest captures are removed first when the count limit is reached.'],
    ['retention-fields', 'max_storage_mb', 'Capture storage limit', 'number', 16, 1024, 1, 'Storage budget in MiB. The camera also reserves free space. Registered people and references do not expire with capture history.'],
    ['integration-fields', 'event_cooldown_seconds', 'Event cooldown', 'number', 1, 3600, 1, 'Minimum seconds between repeat identity events.'],
    ['integration-fields', 'axis_events_enabled', 'Publish AXIS events', 'checkbox', null, null, null, 'Expose application events to camera rules and the camera’s MQTT event publisher.'],
    ['integration-fields', 'webhook_enabled', 'Enable webhook delivery', 'checkbox', null, null, null, 'Send event JSON to your configured endpoint. HTTPS protects its contents in transit.'],
    ['integration-fields', 'webhook_url', 'Webhook URL', 'url', null, null, null, 'Use the endpoint of the application that should receive recognition events.'],
  ];

  function node(tag, className, text) {
    const result = document.createElement(tag);
    if (className) result.className = className;
    if (text !== undefined) result.textContent = String(text);
    return result;
  }

  function icon(name) {
    const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
    svg.setAttribute('aria-hidden', 'true');
    const use = document.createElementNS('http://www.w3.org/2000/svg', 'use');
    use.setAttribute('href', '#i-' + name);
    svg.append(use);
    return svg;
  }

  function apiUrl(operation, params = {}) {
    const url = new URL('api.cgi', location.href);
    url.searchParams.set('op', operation);
    for (const [key, value] of Object.entries(params)) url.searchParams.set(key, String(value));
    return url;
  }

  async function api(operation, payload) {
    const controller = new AbortController();
    const timeout = setTimeout(() => controller.abort(), payload === undefined ? 10000 : 30000);
    try {
      const response = await fetch(apiUrl(operation), {
        method: payload === undefined ? 'GET' : 'POST',
        credentials: 'same-origin', cache: 'no-store', signal: controller.signal,
        headers: payload === undefined ? {'Accept': 'application/json'} : {
          'Accept': 'application/json', 'Content-Type': 'application/json', 'X-FaceLab-Request': '1',
        },
        body: payload === undefined ? undefined : JSON.stringify(payload),
      });
      let data;
      try { data = await response.json(); } catch (_) {
        if (response.status === 401 || response.status === 403) throw new Error('Camera authentication is required. Sign in to the camera and reopen this application.');
        throw new Error('The camera returned an unexpected response (HTTP ' + response.status + '). Check that the application is running.');
      }
      if (!response.ok || data.ok === false) throw new Error(data.message || 'The camera could not complete this request (HTTP ' + response.status + ').');
      return data;
    } catch (error) {
      if (error.name === 'AbortError') throw new Error('The camera did not respond in time. Please try again.');
      if (error instanceof TypeError) throw new Error('Could not reach the application. Check your connection and the camera’s Apps page.');
      throw error;
    } finally { clearTimeout(timeout); }
  }

  // VAPIX is a separate, administrator-authenticated API on this same camera.
  // Client configuration can contain credentials: only its status fields are read.
  async function mqttRequest(endpoint, method, params, version) {
    const controller = new AbortController();
    const timeout = setTimeout(() => controller.abort(), 10000);
    const body = {method, context: 'face-lab'};
    if (version) body.apiVersion = version;
    if (params !== undefined) body.params = params;
    try {
      const response = await fetch('/axis-cgi/mqtt/' + endpoint + '.cgi', {
        method: 'POST', credentials: 'same-origin', cache: 'no-store',
        headers: {'Content-Type': 'application/json', 'Accept': 'application/json'},
        body: JSON.stringify(body), signal: controller.signal,
      });
      if (!response.ok) {
        if (response.status === 401 || response.status === 403) throw new Error('Camera administrator access is required for MQTT configuration.');
        throw new Error('The camera MQTT ' + endpoint + ' API returned HTTP ' + response.status + '. Use the camera’s MQTT settings if this API is unavailable.');
      }
      let result;
      try { result = await response.json(); } catch (_) { throw new Error('The camera MQTT API returned an unsupported response. Open the camera’s MQTT settings.'); }
      if (!result || typeof result !== 'object' || Array.isArray(result)) throw new Error('The camera MQTT API returned an unsupported response.');
      if (result.error) {
        const rawCode = String(result.error.code ?? 'unknown');
        const code = /^[a-zA-Z0-9_-]{1,32}$/.test(rawCode) ? rawCode : 'unknown';
        // Never surface native response bodies or error messages: they may
        // contain a broker URL, user name or other camera credentials.
        throw new Error('Camera MQTT ' + endpoint + ' API error ' + code + '. Check administrator access and the camera’s MQTT settings.');
      }
      return result.data || {};
    } catch (error) {
      if (error.name === 'AbortError') throw new Error('The camera MQTT API did not respond in time.');
      if (error instanceof TypeError) throw new Error('Could not reach the camera MQTT API. Check your camera connection.');
      throw error;
    } finally { clearTimeout(timeout); }
  }

  async function mqttVersion(endpoint, force = false) {
    const key = endpoint === 'client' ? 'clientVersion' : 'eventVersion';
    if (state.mqtt[key] && !force) return state.mqtt[key];
    state.mqtt[key] = null;
    const response = await mqttRequest(endpoint, 'getSupportedVersions');
    const versions = Array.isArray(response.apiVersions) ? response.apiVersions.filter((version) => typeof version === 'string' && /^1\.\d+$/.test(version)) : [];
    if (!versions.length) throw new Error('This camera does not advertise a supported MQTT ' + endpoint + ' API version. Configure MQTT in the camera interface.');
    versions.sort((a, b) => Number(b.split('.')[1]) - Number(a.split('.')[1]));
    state.mqtt[key] = versions[0];
    return versions[0];
  }

  async function readMqttClient(force = false) {
    const version = await mqttVersion('client', force);
    const response = await mqttRequest('client', 'getClientStatus', {}, version);
    const status = response.status;
    if (!status || !['active', 'inactive'].includes(status.state) || !['connected', 'disconnected'].includes(status.connectionStatus)) {
      throw new Error('The camera returned an unfamiliar MQTT client state. Verify it in the camera interface.');
    }
    // Deliberately do not retain response.config or other client fields.
    return {state: status.state, connection: status.connectionStatus};
  }

  async function readMqttPublication(force = false) {
    const version = await mqttVersion('event', force);
    const response = await mqttRequest('event', 'getEventPublicationConfig', {}, version);
    const config = response.eventPublicationConfig;
    if (!config || typeof config !== 'object' || Array.isArray(config) || !Array.isArray(config.eventFilterList) ||
      config.eventFilterList.some((filter) => !filter || typeof filter !== 'object' || typeof filter.topicFilter !== 'string')) {
      throw new Error('The camera returned an unfamiliar MQTT event configuration. Use the camera interface to preserve its settings.');
    }
    return config;
  }

  function faceLabPublished(config) {
    if (!config) return false;
    return config.eventFilterList.some((filter) => {
      const expression = filter.topicFilter.trim().replace(/^tnsaxis:/, 'axis:');
      return expression === 'axis:CameraApplicationPlatform/FaceRecognitionLab//.' || expression === 'axis:CameraApplicationPlatform//.';
    });
  }

  async function checkMqttStatus() {
    if (state.mqtt.working) return;
    state.mqtt.working = true; state.mqtt.error = ''; renderIntegrations();
    try {
      const [client, publication] = await Promise.allSettled([readMqttClient(true), readMqttPublication(true)]);
      const errors = [];
      if (client.status === 'fulfilled') {
        state.mqtt.connection = client.value.connection; state.mqtt.clientState = client.value.state; state.mqtt.clientCheckedAt = new Date().toISOString();
      } else { state.mqtt.connection = null; state.mqtt.clientState = null; state.mqtt.clientCheckedAt = null; errors.push(client.reason.message); }
      if (publication.status === 'fulfilled') { state.mqtt.config = publication.value; state.mqtt.configCheckedAt = new Date().toISOString(); }
      else { state.mqtt.config = null; state.mqtt.configCheckedAt = null; errors.push(publication.reason.message); }
      state.mqtt.error = errors.join(' ');
    } finally { state.mqtt.working = false; renderIntegrations(); }
  }

  async function prepareMqttPublication() {
    if (state.mqtt.working) return;
    if (!state.snapshot.settings.axis_events_enabled) { toast('Enable and save AXIS events before enabling Face Lab publishing.', 'error'); return; }
    state.mqtt.working = true; state.mqtt.error = ''; renderIntegrations();
    try {
      const current = await readMqttPublication();
      state.mqtt.config = current; state.mqtt.configCheckedAt = new Date().toISOString();
      if (faceLabPublished(current)) { toast('An existing event filter already includes Face Recognition Lab.'); return; }
      const count = current.eventFilterList.length;
      confirm('Enable Face Lab publishing?', 'Add the Face Recognition Lab event filter to the camera’s MQTT publisher? ' + count + ' existing filter' + (count === 1 ? '' : 's') + ' and all publication options will be preserved. The new filter uses QoS 1 and does not retain messages. Broker credentials and connection settings stay unchanged.' + (count ? ' Overlapping event filters can produce duplicate messages.' : ''), 'Enable publishing', async () => {
        state.mqtt.working = true; state.mqtt.error = ''; renderIntegrations();
        try {
          // Re-read at confirmation time so intervening changes by an operator
          // are preserved. No broker settings are modified by this operation.
          const latest = await readMqttPublication();
          if (!faceLabPublished(latest)) {
            const merged = JSON.parse(JSON.stringify(latest));
            merged.eventFilterList.push({topicFilter: 'axis:CameraApplicationPlatform/FaceRecognitionLab//.', qos: 1, retain: 'none'});
            await mqttRequest('event', 'configureEventPublication', merged, await mqttVersion('event'));
          }
          const verified = await readMqttPublication();
          if (!faceLabPublished(verified)) throw new Error('The camera did not return the Face Lab event filter after saving. Check MQTT event publication in the camera interface.');
          state.mqtt.config = verified; state.mqtt.configCheckedAt = new Date().toISOString();
          toast('Face Lab publishing is configured. Send an AXIS test event and verify it in your MQTT receiver.');
        } catch (error) { state.mqtt.error = error.message; throw error; }
        finally { state.mqtt.working = false; renderIntegrations(); }
      }, 'primary');
    } catch (error) { state.mqtt.error = error.message; }
    finally { state.mqtt.working = false; renderIntegrations(); }
  }

  const number = (value) => typeof value === 'number' && Number.isFinite(value) ? value : null;
  const score = (value) => number(value) === null ? '—' : (value * 100).toFixed(1) + '%';
  const integer = (value) => number(value) === null ? '—' : Math.round(value).toLocaleString();
  const clamp = (value, min, max) => Math.min(max, Math.max(min, value));

  function time(value, full = false) {
    if (!value) return '—';
    const date = new Date(value);
    if (Number.isNaN(date.getTime())) return '—';
    return full ? date.toLocaleString() : date.toLocaleTimeString([], {hour: '2-digit', minute: '2-digit', second: '2-digit'});
  }

  function bytes(value) {
    return number(value) === null ? '—' : (value / 1048576).toFixed(1) + ' MiB';
  }

  function faceLabel(face) {
    if (face.state === 'recognized') return face.name || 'Known person';
    if (face.state === 'pending') return 'Confirming';
    if (face.state === 'low_quality') return 'Quality check';
    return 'Unknown';
  }

  function faceClass(face) {
    return face.state === 'recognized' ? 'known' : face.state === 'low_quality' || face.state === 'pending' ? 'quality' : 'unknown';
  }

  function qualityReasons(capture) {
    return Array.isArray(capture.quality?.reasons) ? capture.quality.reasons.filter((value) => typeof value === 'string') : [];
  }

  function eligible(capture) {
    return capture.eligible !== false && capture.state !== 'low_quality' && qualityReasons(capture).length === 0;
  }

  function setError(id, message) {
    $(id).textContent = message || '';
    $(id).hidden = !message;
  }

  function toast(message, kind = 'success') {
    const item = node('div', 'toast ' + kind);
    item.append(icon(kind === 'error' ? 'alert' : 'check'), node('span', '', message));
    $('toast-region').append(item);
    while ($('toast-region').children.length > 2) $('toast-region').firstElementChild.remove();
    setTimeout(() => item.remove(), 6500);
  }

  function onlineButton(button, unavailable = false) {
    button.dataset.online = 'true';
    button.dataset.unavailable = unavailable ? 'true' : 'false';
    button.disabled = !state.connected || unavailable || button.dataset.busy === 'true';
    return button;
  }

  function syncButtons() {
    document.querySelectorAll('[data-online]').forEach((button) => {
      button.disabled = !state.connected || button.dataset.unavailable === 'true' || button.dataset.busy === 'true';
    });
    $('save-settings').disabled = !state.connected || !state.settingsDirty || $('save-settings').dataset.busy === 'true';
    $('discard-settings').disabled = !state.settingsDirty;
  }

  async function busy(button, work, errorId) {
    if (button.dataset.busy === 'true') return;
    button.dataset.busy = 'true';
    button.disabled = true;
    button.setAttribute('aria-busy', 'true');
    const controls = [...(button.closest('form')?.querySelectorAll('input, select, textarea') || [])].map((input) => [input, input.disabled]);
    controls.forEach(([input]) => { input.disabled = true; });
    if (errorId) setError(errorId, '');
    try { await work(); } catch (error) {
      if (errorId) setError(errorId, error.message); else toast(error.message, 'error');
    } finally {
      delete button.dataset.busy;
      button.removeAttribute('aria-busy');
      button.disabled = false;
      controls.forEach(([input, disabled]) => { input.disabled = disabled; });
      syncButtons();
    }
  }

  function emptyState(container, symbol, title, description, compact = false) {
    const box = node('div', 'empty-state ' + (compact ? 'compact' : 'full-width'));
    box.append(icon(symbol), node('h3', '', title), node('p', '', description));
    container.replaceChildren(box);
  }

  function replaceList(container, fragment) {
    const focused = container.contains(document.activeElement) ? document.activeElement.dataset.focusKey : null;
    container.replaceChildren(fragment);
    if (focused) container.querySelector('[data-focus-key="' + CSS.escape(focused) + '"]')?.focus({preventScroll: true});
  }

  function image(operation, id, alt, className) {
    const result = node('img', className);
    result.src = apiUrl(operation, {id});
    result.alt = alt;
    result.loading = 'lazy';
    result.decoding = 'async';
    result.addEventListener('error', () => {
      result.classList.add('image-unavailable');
      result.alt = 'Image unavailable';
    }, {once: true});
    return result;
  }

  function navigate() {
    const requested = location.hash.slice(1);
    state.view = Object.hasOwn(titles, requested) ? requested : 'live';
    document.querySelectorAll('.view').forEach((view) => { view.hidden = view.id !== 'view-' + state.view; });
    document.querySelectorAll('[data-view]').forEach((link) => {
      const active = link.dataset.view === state.view;
      link.classList.toggle('active', active);
      if (active) link.setAttribute('aria-current', 'page'); else link.removeAttribute('aria-current');
    });
    $('page-title').textContent = titles[state.view];
    document.title = titles[state.view] + ' · Face Recognition Lab';
    if (state.view === 'live' && state.snapshot) requestFrame(state.snapshot);
  }

  function connection(ok, message) {
    state.connected = ok;
    const indicator = $('connection-status');
    indicator.className = 'connection-pill ' + (ok ? 'online' : 'offline');
    indicator.replaceChildren(node('span'), document.createTextNode(ok ? 'Connected' : 'Disconnected'));
    $('connection-banner').hidden = ok && !message;
    $('reconnect-button').hidden = ok;
    if (!ok || message) {
      $('connection-error-title').textContent = ok ? 'Application notice' : 'Application unavailable';
      $('connection-error').textContent = message || 'Check your connection and make sure Face Recognition Lab is running.';
    }
    if (!ok) {
      $('stream-status').textContent = 'OFFLINE';
      $('stream-status').className = 'tiny-badge offline';
      if (!state.frameUrl) {
        $('video-empty-title').textContent = 'Camera unavailable';
        $('video-empty-description').textContent = 'Live frames will resume when the connection returns.';
      }
    }
    syncButtons();
  }

  function schedulePoll(delay) {
    clearTimeout(state.pollTimer);
    state.pollTimer = setTimeout(poll, delay);
  }

  async function poll() {
    if (state.polling) { state.repoll = true; return; }
    state.polling = true;
    clearTimeout(state.pollTimer);
    try {
      const snapshot = await api('state');
      if (!snapshot.status || !Array.isArray(snapshot.faces) || !Array.isArray(snapshot.captures) || !Array.isArray(snapshot.people) || !Array.isArray(snapshot.events) || !snapshot.settings) {
        throw new Error('This application page and the camera API use different versions. Refresh the page after updating the app.');
      }
      state.failures = 0;
      state.lastReceived = Date.now();
      state.snapshot = snapshot;
      const notices = [snapshot.status.error, snapshot.status.storage_error];
      if (!snapshot.status.running && !snapshot.status.error) notices.push('The analysis engine has not produced a recent frame. Check the application log if this continues.');
      connection(true, notices.filter(Boolean).join(' '));
      render(snapshot);
    } catch (error) {
      state.failures += 1;
      connection(false, error.message);
    } finally {
      state.polling = false;
      const immediate = state.repoll;
      state.repoll = false;
      schedulePoll(immediate ? 0 : state.failures ? Math.min(15000, 1500 * state.failures) : document.hidden ? 5000 : 1000);
    }
  }

  function requestRefresh() {
    if (state.polling) state.repoll = true; else schedulePoll(0);
  }

  function changed(key, value) {
    const encoded = JSON.stringify(value);
    if (state.renderKeys[key] === encoded) return false;
    state.renderKeys[key] = encoded;
    return true;
  }

  function render(snapshot) {
    const status = snapshot.status;
    const camera = snapshot.camera || {};
    $('version-label').textContent = 'Face Recognition Lab ' + (snapshot.version || '');
    $('device-name').textContent = camera.model || 'AXIS camera';
    $('device-detail').textContent = [camera.backend ? camera.backend + ' inference' : '', camera.width && camera.height ? camera.width + ' × ' + camera.height : ''].filter(Boolean).join(' · ');
    $('last-update').textContent = 'Updated ' + time(new Date().toISOString());
    $('metric-faces').textContent = integer(snapshot.faces.length);
    $('metric-known').textContent = integer(snapshot.faces.filter((face) => face.state === 'recognized').length);
    $('metric-unknown').textContent = integer(snapshot.faces.filter((face) => face.state !== 'recognized').length);
    $('metric-frame-detail').textContent = camera.width && camera.height ? camera.width + ' × ' + camera.height + ' analysis' : 'Latest analyzed frame';
    $('metric-fps').textContent = number(status.fps) === null ? '—' : status.fps.toFixed(1);
    $('metric-inference').textContent = number(status.inference_ms) === null ? 'Measured on the device' : Math.round(status.inference_ms) + ' ms latest analysis';
    $('nav-capture-count').textContent = integer(status.captures_count ?? snapshot.captures.length);
    $('nav-people-count').textContent = integer(snapshot.people.length);
    const visibleIds = new Set(snapshot.captures.map((capture) => String(capture.id)));
    for (const selected of state.selected) if (!visibleIds.has(selected)) state.selected.delete(selected);
    if (changed('captures', snapshot.captures)) { renderCaptures(); renderRecent(); renderEvents(); }
    if (changed('people', snapshot.people)) renderPeople();
    if (changed('events', snapshot.events)) renderEvents();
    if (changed('integrations', [snapshot.integrations, snapshot.settings.axis_events_enabled, snapshot.settings.webhook_enabled])) renderIntegrations();
    if (!state.settingsDirty && changed('settings', snapshot.settings)) fillSettings(snapshot.settings);
    const total = status.captures_count ?? snapshot.captures.length;
    $('capture-storage').textContent = 'Newest ' + snapshot.captures.length + ' of ' + integer(total) + ' captures · ' + bytes(status.storage_bytes) + ' / ' + bytes(status.storage_limit_bytes) + ' · up to ' + snapshot.settings.retention_days + ' days';
    onlineButton($('clear-captures'), !total);
    onlineButton($('clear-events'), !snapshot.events.length);
    onlineButton($('export-events'), !snapshot.events.length);
    onlineButton($('export-gallery'), !snapshot.people.length);
    onlineButton($('import-gallery'));
    updateSelection();
    requestFrame(snapshot);
    updateStreamHealth(snapshot);
    syncButtons();
  }

  function updateStreamHealth(snapshot) {
    if (!state.connected || $('pause-preview').checked) return;
    if (number(snapshot.status.frame_age_seconds) !== null && snapshot.status.frame_age_seconds >= 5) {
      $('stream-status').textContent = 'STALE FRAME';
      $('stream-status').className = 'tiny-badge offline';
    } else if (!snapshot.status.running) {
      $('stream-status').textContent = 'WAITING FOR ENGINE';
      $('stream-status').className = 'tiny-badge offline';
    } else if (state.lastFrameReceived && Date.now() - state.lastFrameReceived > 10000) {
      $('stream-status').textContent = 'STALE FRAME';
      $('stream-status').className = 'tiny-badge offline';
    } else if (state.frameUrl) {
      $('stream-status').textContent = 'LIVE';
      $('stream-status').className = 'tiny-badge live';
    }
  }

  function requestFrame(snapshot) {
    if (document.hidden || state.view !== 'live' || $('pause-preview').checked || !snapshot.status.running) return;
    const sequence = snapshot.status.frame_seq;
    if (sequence === undefined || sequence === null || sequence === state.displayedSeq) return;
    state.requestedFrame = snapshot;
    if (!state.frameLoading) loadFrame();
  }

  async function loadFrame() {
    const snapshot = state.requestedFrame;
    state.requestedFrame = null;
    if (!snapshot || $('pause-preview').checked || document.hidden) return;
    state.frameLoading = true;
    const generation = state.frameGeneration;
    const controller = new AbortController();
    const timeout = setTimeout(() => controller.abort(), 8000);
    let objectUrl;
    try {
      const response = await fetch(apiUrl('frame', {seq: snapshot.status.frame_seq}), {credentials: 'same-origin', cache: 'no-store', signal: controller.signal});
      if (response.status === 404) return; // A newer inference evicted this frame; the next poll supplies its matching sequence.
      if (!response.ok) throw new Error('Frame HTTP ' + response.status);
      objectUrl = URL.createObjectURL(await response.blob());
      const decoded = new Image();
      decoded.src = objectUrl;
      await decoded.decode();
      if (generation !== state.frameGeneration || $('pause-preview').checked || document.hidden || !state.connected) return;
      const previous = state.frameUrl;
      state.frameUrl = objectUrl;
      objectUrl = null;
      $('live-image').src = state.frameUrl;
      $('live-image').hidden = false;
      $('video-empty').hidden = true;
      if (decoded.naturalWidth && decoded.naturalHeight) $('video-stage').style.aspectRatio = decoded.naturalWidth + ' / ' + decoded.naturalHeight;
      state.displayedSeq = snapshot.status.frame_seq;
      state.lastFrameReceived = Date.now();
      renderOverlays(snapshot.faces);
      $('frame-timestamp').textContent = 'Frame ' + time(snapshot.status.frame_at);
      $('stream-status').textContent = 'LIVE';
      $('stream-status').className = 'tiny-badge live';
      if (previous) URL.revokeObjectURL(previous);
    } catch (_) {
      if (state.connected && !$('pause-preview').checked) {
        $('stream-status').textContent = 'RETRYING';
        $('stream-status').className = 'tiny-badge offline';
        if (!state.frameUrl) {
          $('video-empty-title').textContent = 'Waiting for a camera frame';
          $('video-empty-description').textContent = 'The application is reachable. The preview will retry automatically.';
        }
      }
    } finally {
      clearTimeout(timeout);
      if (objectUrl) URL.revokeObjectURL(objectUrl);
      state.frameLoading = false;
      if (state.requestedFrame && state.requestedFrame.status.frame_seq !== state.displayedSeq) loadFrame();
    }
  }

  function renderOverlays(faces) {
    const fragment = document.createDocumentFragment();
    const labels = document.createDocumentFragment();
    for (const face of faces) {
      const box = face.bbox || {};
      if ([box.x, box.y, box.w, box.h].every((value) => number(value) !== null)) {
        const x = clamp(box.x, 0, 1), y = clamp(box.y, 0, 1);
        const overlay = node('div', 'face-box ' + faceClass(face));
        overlay.style.left = x * 100 + '%'; overlay.style.top = y * 100 + '%';
        overlay.style.width = clamp(box.w, 0, 1 - x) * 100 + '%';
        overlay.style.height = clamp(box.h, 0, 1 - y) * 100 + '%';
        const label = node('span', 'face-label', faceLabel(face) + (number(face.similarity) !== null ? ' · sim ' + score(face.similarity) : ''));
        if (y < 0.08) label.classList.add('label-inside');
        if (x > 0.72) label.classList.add('label-right');
        overlay.append(label);
        fragment.append(overlay);
      }
      const label = node('div', 'live-face-result');
      label.append(node('span', 'legend-dot ' + faceClass(face)), node('strong', '', faceLabel(face)), node('span', 'muted', 'Detection ' + score(face.detection_score) + ' · Similarity ' + score(face.similarity)));
      const reasons = qualityReasons(face);
      if (reasons.length) label.append(node('span', 'quality-reasons', reasons.join(', ').replaceAll('_', ' ')));
      labels.append(label);
    }
    $('face-overlays').replaceChildren(fragment);
    if (!faces.length) labels.append(node('span', 'muted small', 'No face in this analyzed frame.'));
    $('live-face-list').replaceChildren(labels);
  }

  function renderRecent() {
    const captures = state.snapshot.captures.slice(0, 5);
    if (!captures.length) { emptyState($('recent-captures'), 'captures', 'No captures yet', 'Qualifying faces appear here as the camera sees them.', true); return; }
    const fragment = document.createDocumentFragment();
    for (const capture of captures) {
      const button = onlineButton(node('button', 'recent-capture'));
      button.type = 'button';
      button.dataset.focusKey = 'recent-' + capture.id;
      button.append(image('capture', capture.id, 'Face captured ' + time(capture.timestamp)));
      const detail = node('span', 'recent-capture-detail');
      detail.append(node('strong', '', faceLabel(capture)), node('span', '', 'Similarity ' + score(capture.similarity)), node('small', '', time(capture.timestamp)));
      button.append(detail, icon('arrow'));
      button.addEventListener('click', () => openEnrollment([capture.id]));
      fragment.append(button);
    }
    replaceList($('recent-captures'), fragment);
  }

  function renderCaptures() {
    const all = state.snapshot?.captures || [];
    const captures = all.filter((capture) => state.captureFilter === 'all' || (state.captureFilter === 'known' ? capture.state === 'recognized' : capture.state !== 'recognized'));
    if (!captures.length) {
      emptyState($('capture-grid'), 'captures', all.length ? 'No captures match this filter' : 'Your capture gallery is empty', all.length ? 'Choose All faces to see the latest captures.' : 'Captures appear after a face passes the configured checks.');
      return;
    }
    const fragment = document.createDocumentFragment();
    for (const capture of captures) {
      const card = node('article', 'capture-card');
      card.classList.toggle('selected', state.selected.has(String(capture.id)));
      const thumb = node('div', 'thumb-wrap');
      thumb.append(image('capture', capture.id, 'Face captured ' + time(capture.timestamp, true)), node('span', 'capture-badge ' + faceClass(capture), faceLabel(capture)));
      const selection = node('label', 'capture-select');
      const checkbox = node('input'); checkbox.type = 'checkbox'; checkbox.checked = state.selected.has(String(capture.id)); checkbox.disabled = !eligible(capture);
      checkbox.dataset.focusKey = 'select-' + capture.id;
      checkbox.setAttribute('aria-label', 'Select capture from ' + time(capture.timestamp, true));
      checkbox.addEventListener('change', () => {
        if (checkbox.checked && state.selected.size >= 20) { checkbox.checked = false; toast('Select up to 20 references for one person.', 'error'); return; }
        if (checkbox.checked) state.selected.add(String(capture.id)); else state.selected.delete(String(capture.id));
        card.classList.toggle('selected', checkbox.checked); updateSelection();
      });
      selection.append(checkbox); thumb.append(selection);
      const body = node('div', 'capture-card-body');
      body.append(node('div', 'capture-card-title', time(capture.timestamp, true)));
      const scores = node('div', 'score-pair');
      for (const [label, value] of [['Detection', capture.detection_score], ['Similarity', capture.similarity]]) {
        const part = node('div'); part.append(node('span', '', label), node('strong', '', score(value))); scores.append(part);
      }
      body.append(scores);
      const quality = capture.quality || {};
      const qualityText = qualityReasons(capture).length ? qualityReasons(capture).join(', ').replaceAll('_', ' ') : number(quality.face_width) !== null ? Math.round(quality.face_width) + ' px face · Sharpness ' + (number(quality.blur) === null ? '—' : Math.round(quality.blur)) : eligible(capture) ? 'Available for enrollment' : 'Not eligible for enrollment';
      body.append(node('p', 'capture-quality', qualityText));
      const actions = node('div', 'capture-actions');
      const register = onlineButton(node('button', 'button secondary', 'Register face'), !eligible(capture)); register.type = 'button';
      register.dataset.focusKey = 'register-' + capture.id;
      register.setAttribute('aria-label', 'Register face captured ' + time(capture.timestamp, true));
      register.addEventListener('click', () => openEnrollment([capture.id]));
      const remove = onlineButton(node('button', 'icon-button')); remove.type = 'button'; remove.setAttribute('aria-label', 'Delete capture from ' + time(capture.timestamp, true)); remove.append(icon('trash'));
      remove.dataset.focusKey = 'delete-' + capture.id;
      remove.addEventListener('click', () => confirm('Delete capture?', 'This removes this captured image from history. Saved person references remain available.', 'Delete capture', async () => {
        await api('capture_delete', {id: capture.id}); state.selected.delete(String(capture.id)); requestRefresh(); toast('Capture deleted.');
      }));
      actions.append(register, remove); body.append(actions); card.append(thumb, body); fragment.append(card);
    }
    replaceList($('capture-grid'), fragment);
  }

  function updateSelection() {
    $('capture-selection').hidden = !state.selected.size;
    $('selection-count').textContent = state.selected.size + ' capture' + (state.selected.size === 1 ? '' : 's') + ' selected';
    onlineButton($('register-selected'), !state.selected.size);
  }

  function renderPeople() {
    const people = state.snapshot?.people || [];
    const query = $('people-search').value.trim().toLocaleLowerCase();
    const shown = people.filter((person) => String(person.name || '').toLocaleLowerCase().includes(query));
    $('people-summary').textContent = integer(people.length) + ' people · ' + integer(people.reduce((total, person) => total + (Number(person.templates) || 0), 0)) + ' references';
    if (!shown.length) { emptyState($('people-grid'), 'people', people.length ? 'No matching people' : 'No one registered yet', people.length ? 'Try another name.' : 'Register a clear face from Face captures to create your first person.'); return; }
    const fragment = document.createDocumentFragment();
    for (const person of shown) {
      const card = node('article', 'person-card');
      const heading = node('div', 'person-card-top');
      const avatar = node('div', 'person-avatar', String(person.name || '?').split(/\s+/).slice(0, 2).map((part) => part[0]).join('').toLocaleUpperCase());
      if (person.portrait_url) { const portrait = image('portrait', person.id, 'Reference portrait for ' + person.name); portrait.addEventListener('error', () => portrait.remove(), {once: true}); avatar.append(portrait); }
      const title = node('div'); title.append(node('h3', '', person.name || 'Unnamed person'), node('p', 'muted', integer(person.templates) + ' saved reference' + (person.templates === 1 ? '' : 's')));
      heading.append(avatar, title);
      const footer = node('div', 'person-card-bottom');
      footer.append(node('span', 'muted small', person.created_at ? 'Added ' + time(person.created_at, true) : 'Stored on this camera'));
      const manage = onlineButton(node('button', 'button secondary', 'Manage')); manage.type = 'button'; manage.setAttribute('aria-label', 'Manage ' + person.name); manage.addEventListener('click', () => openPerson(person.id)); footer.append(manage);
      manage.dataset.focusKey = 'manage-' + person.id;
      card.append(heading, footer); fragment.append(card);
    }
    replaceList($('people-grid'), fragment);
  }

  function renderEvents() {
    const events = state.snapshot.events;
    $('event-count').textContent = 'Newest ' + events.length + ' events · times shown in your browser’s time zone';
    const fragment = document.createDocumentFragment();
    for (const event of events) {
      const row = node('tr');
      const at = node('td', 'event-time', time(event.timestamp, true)); at.title = event.timestamp || '';
      const type = node('td'); type.append(node('span', 'event-type ' + (event.type === 'recognized' ? 'known' : event.type === 'unknown' ? 'unknown' : ''), event.type === 'recognized' ? 'Known person' : event.type === 'unknown' ? 'Unknown face' : event.type === 'test' ? 'Integration test' : event.type));
      const person = node('td', '', event.person_name || (event.type === 'unknown' ? 'Unknown' : '—'));
      const similarity = node('td', '', score(event.similarity));
      const delivery = node('td', 'delivery-cell');
      const results = event.delivery || {};
      for (const channel of ['axis', 'webhook']) {
        const result = results[channel];
        if (!result) continue;
        const sent = result.status === 'sent';
        const channelName = channel === 'axis' ? 'AXIS' : 'Webhook';
        const label = sent ? channel === 'axis' ? 'AXIS accepted' : 'Webhook delivered' : channelName + ' ' + (result.status || 'not reported');
        const badge = node('span', 'delivery-badge ' + (sent ? 'sent' : result.status === 'failed' || result.status === 'dropped' ? 'failed' : ''), label);
        const details = [result.timestamp ? time(result.timestamp, true) : '', result.http_status ? 'HTTP ' + result.http_status : '', result.error || ''].filter(Boolean).join(' · ');
        badge.title = details; badge.setAttribute('aria-label', label + (details ? '. ' + details : '')); delivery.append(badge);
        if (result.error) delivery.append(node('small', 'delivery-error', result.error));
      }
      if (!delivery.childNodes.length) delivery.append(node('span', 'muted', 'No result recorded'));
      const capture = node('td');
      const available = state.snapshot.captures.some((item) => item.id === event.capture_id);
      if (available) { const view = onlineButton(node('button', 'text-button', 'View capture')); view.type = 'button'; view.dataset.focusKey = 'event-' + event.id; view.addEventListener('click', () => openEnrollment([event.capture_id])); capture.append(view); } else capture.textContent = event.capture_id ? 'Outside recent list' : '—';
      row.append(at, type, person, similarity, delivery, capture); fragment.append(row);
    }
    if (!events.length) { const row = node('tr'); const cell = node('td', 'table-empty', 'No recognition events yet.'); cell.colSpan = 6; row.append(cell); fragment.append(row); }
    replaceList($('events-body'), fragment);
  }

  function renderIntegrations() {
    const integrations = state.snapshot.integrations || {};
    const axis = integrations.axis || {}, webhook = integrations.webhook || {}, mqtt = integrations.mqtt || {};
    const observed = state.mqtt;
    const mqttLabel = observed.working ? 'Checking…' : observed.clientState === 'inactive' ? 'Client inactive' : observed.connection === 'connected' ? 'Camera connected' : observed.connection === 'disconnected' ? 'Disconnected' : 'Not verified here';
    const mqttDetails = observed.clientCheckedAt ? 'Camera status checked ' + time(observed.clientCheckedAt) : 'Camera-managed event publisher';
    const mqttExplanation = (observed.config ? faceLabPublished(observed.config) ? 'Face Lab event filter is configured. ' : 'Face Lab event filter has not been added. ' : '') + 'Message receipt at your MQTT receiver is not verified here.';
    const cards = [
      ['AXIS events', state.snapshot.settings.axis_events_enabled ? axis.ready ? 'Ready' : 'Not ready' : 'Disabled', 'Accepted ' + integer(axis.sent || 0) + ' · Pending ' + integer(axis.pending || 0) + ' · Failed ' + integer(axis.failed || 0) + ' · Dropped ' + integer(axis.dropped || 0), axis.error, !!axis.ready && !!state.snapshot.settings.axis_events_enabled],
      ['Webhook', webhook.enabled ? 'Enabled' : 'Disabled', 'Delivered ' + integer(webhook.delivered || 0) + ' · Pending ' + integer(webhook.pending || 0) + ' · Failed ' + integer(webhook.failed || 0) + ' · Dropped ' + integer(webhook.dropped || 0), webhook.error || (webhook.last_http ? 'Last HTTP status: ' + webhook.last_http : ''), !!webhook.enabled && !webhook.error],
      ['MQTT', mqttLabel, mqttDetails, mqttExplanation, observed.connection === 'connected' && observed.clientState === 'active' && !observed.working],
    ];
    const fragment = document.createDocumentFragment();
    for (const [title, label, details, error, ready] of cards) {
      const card = node('div', 'integration-card');
      const heading = node('div', 'integration-heading'); heading.append(node('span', 'status-dot ' + (ready ? 'ready' : '')), node('strong', '', title), node('span', 'integration-label', label));
      card.append(heading, node('p', '', details)); if (error) card.append(node('small', 'muted', error)); fragment.append(card);
    }
    $('integration-summary').replaceChildren(fragment);
    const help = $('integration-help');
    const helpContent = document.createDocumentFragment();
    const tests = node('div', 'integration-test-buttons');
    for (const [channel, label] of [['axis', 'Send AXIS test event'], ['webhook', 'Send webhook test event']]) {
      const button = onlineButton(node('button', 'button secondary', label), channel === 'axis' ? !state.snapshot.settings.axis_events_enabled : !state.snapshot.settings.webhook_enabled);
      button.type = 'button';
      button.dataset.focusKey = 'test-' + channel;
      button.addEventListener('click', () => busy(button, async () => {
        await api('integration_test', {channel}); toast('Test event requested. Check integration counters and your receiving system.'); requestRefresh();
      }));
      tests.append(button);
    }
    helpContent.append(tests);
    const mqttHelp = node('div', 'mqtt-help');
    mqttHelp.append(node('h3', '', 'MQTT through the camera'), node('p', '', 'Enable AXIS events above, then connect the camera’s MQTT client to your broker and add this application’s event topic filter:'));
    const mqttActions = node('div', 'integration-test-buttons mqtt-actions');
    const check = onlineButton(node('button', 'button secondary', observed.working ? 'Checking MQTT…' : 'Check MQTT status'), observed.working); check.type = 'button'; check.dataset.focusKey = 'mqtt-check'; check.addEventListener('click', checkMqttStatus);
    const enable = onlineButton(node('button', 'button secondary', faceLabPublished(observed.config) ? 'Face Lab publishing configured' : 'Enable Face Lab publishing'), observed.working || faceLabPublished(observed.config) || !state.snapshot.settings.axis_events_enabled); enable.type = 'button'; enable.dataset.focusKey = 'mqtt-enable'; enable.addEventListener('click', prepareMqttPublication);
    mqttActions.append(check, enable); mqttHelp.append(mqttActions);
    const mqttStatus = node('p', 'mqtt-observation', mqttLabel + '. ' + mqttDetails + '. ' + mqttExplanation); mqttStatus.setAttribute('role', 'status'); mqttHelp.append(mqttStatus);
    if (observed.error) { const error = node('p', 'form-error', observed.error); error.setAttribute('role', 'alert'); mqttHelp.append(error); }
    const topic = node('code', 'topic-filter', mqtt.topic_filter || 'axis:CameraApplicationPlatform/FaceRecognitionLab//.'); mqttHelp.append(topic);
    const link = node('a', 'text-link', 'Open camera settings'); link.href = '/camera/index.html'; link.target = '_blank'; link.rel = 'noopener'; link.append(icon('arrow')); mqttHelp.append(link);
    mqttHelp.append(node('p', '', 'In the camera interface, open System → MQTT. AXIS event rules are configured under System → Events → Rules.'));
    mqttHelp.append(node('small', 'muted', 'This is an AXIS event-filter expression. The final broker topic depends on the camera’s MQTT publisher configuration. Check MQTT status reads the native camera API; enabling publication adds only this filter and preserves the existing options. Broker credentials remain in the camera interface.'));
    helpContent.append(mqttHelp);
    replaceList(help, helpContent);
  }

  function buildSettings() {
    for (const [container, key, title, type, min, max, step, description] of fieldDefinitions) {
      const label = node('label', type === 'checkbox' ? 'checkbox-field' : 'field');
      const input = node('input'); input.id = 'setting-' + key; input.name = key; input.type = type; input.disabled = true;
      input.dataset.setting = key;
      if (type === 'number') { input.min = min; input.max = max; input.step = step; input.required = true; }
      if (type === 'url') { input.placeholder = 'https://your-server.example/events'; input.maxLength = 2048; label.classList.add('full-span'); }
      if (type === 'checkbox') { const copy = node('span', 'checkbox-copy'); copy.append(node('strong', '', title), node('small', '', description)); label.append(input, copy); }
      else label.append(node('span', '', title), input, node('small', '', description));
      input.addEventListener('input', markSettingsDirty); input.addEventListener('change', markSettingsDirty);
      $(container).append(label);
    }
    const token = node('label', 'field full-span');
    const input = node('input'); input.id = 'setting-webhook_token'; input.type = 'password'; input.autocomplete = 'new-password'; input.maxLength = 512; input.placeholder = 'Leave blank to keep the current token'; input.disabled = true; input.addEventListener('input', markSettingsDirty);
    const tokenStatus = node('small', '', 'No token status received.'); tokenStatus.id = 'token-status';
    token.append(node('span', '', 'Webhook bearer token'), input, tokenStatus); $('integration-fields').append(token);
    const clear = node('label', 'checkbox-field full-span');
    const checkbox = node('input'); checkbox.id = 'clear-webhook-token'; checkbox.type = 'checkbox'; checkbox.disabled = true; checkbox.addEventListener('change', () => { input.disabled = checkbox.checked; if (checkbox.checked) input.value = ''; markSettingsDirty(); });
    clear.append(checkbox, node('span', 'checkbox-copy', 'Remove the saved webhook token when saving settings')); $('integration-fields').append(clear);
  }

  function fillSettings(settings) {
    state.savedSettings = {...settings};
    for (const [, key, , type] of fieldDefinitions) {
      const input = $('setting-' + key);
      if (type === 'checkbox') input.checked = !!settings[key]; else input.value = settings[key] ?? '';
      input.disabled = false;
    }
    $('setting-webhook_token').value = ''; $('setting-webhook_token').disabled = false;
    $('clear-webhook-token').checked = false; $('clear-webhook-token').disabled = false;
    $('token-status').textContent = settings.webhook_token_set ? 'A token is saved on the camera. It is never returned to this page. Enter a new value to replace it.' : 'No token is saved. Enter one only if your receiving endpoint requires it.';
    state.settingsDirty = false; $('unsaved-indicator').hidden = true; setError('settings-error', ''); syncButtons();
  }

  function markSettingsDirty() {
    state.settingsDirty = true; $('unsaved-indicator').hidden = false; syncButtons();
  }

  async function saveSettings(event) {
    event.preventDefault();
    if (!$('settings-form').reportValidity()) return;
    await busy($('save-settings'), async () => {
      const payload = {};
      for (const [, key, , type] of fieldDefinitions) {
        const input = $('setting-' + key);
        const value = type === 'checkbox' ? input.checked : type === 'number' ? Number(input.value) : input.value.trim();
        if (value !== state.savedSettings[key]) payload[key] = value;
      }
      if ($('setting-webhook_token').value) payload.webhook_token = $('setting-webhook_token').value;
      if ($('clear-webhook-token').checked) payload.webhook_token = '';
      if ($('setting-webhook_enabled').checked && !$('setting-webhook_url').value.trim()) throw new Error('Enter a webhook URL before enabling delivery.');
      await api('settings', payload);
      state.settingsDirty = false; delete state.renderKeys.settings;
      $('unsaved-indicator').hidden = true; $('setting-webhook_token').value = '';
      toast('Settings saved. New observations will use the updated settings.'); requestRefresh();
    }, 'settings-error');
  }

  function openEnrollment(ids) {
    if (ids.length > 20) { toast('Select up to 20 reference captures for one person.', 'error'); return; }
    const captures = ids.map((id) => state.snapshot.captures.find((item) => String(item.id) === String(id))).filter(Boolean);
    if (captures.length !== ids.length) { toast('One of these captures is no longer in the recent list. Select a current capture.', 'error'); requestRefresh(); return; }
    state.enrollIds = captures.map((capture) => capture.id);
    const capture = captures[0];
    $('enroll-title').textContent = captures.length === 1 ? 'Register this face' : 'Register ' + captures.length + ' references';
    $('enroll-image').src = apiUrl('capture', {id: capture.id});
    $('enroll-capture-detail').textContent = captures.length === 1 ? time(capture.timestamp, true) + ' · Detection ' + score(capture.detection_score) : captures.length + ' captures selected. All must belong to the same person.';
    $('enroll-name').value = ''; $('enroll-mode').value = 'new';
    const options = state.snapshot.people.map((person) => { const option = node('option', '', person.name); option.value = person.id; return option; });
    $('enroll-person').replaceChildren(...options);
    $('enroll-mode').querySelector('option[value="existing"]').disabled = !options.length;
    if (capture.person_id && state.snapshot.people.some((person) => person.id === capture.person_id)) { $('enroll-mode').value = 'existing'; $('enroll-person').value = capture.person_id; }
    const unsuitable = captures.filter((item) => !eligible(item));
    $('enroll-quality').hidden = !unsuitable.length;
    $('enroll-quality').textContent = unsuitable.length ? 'This selection does not pass the enrollment quality checks. Choose a clearer face capture with a larger, sharper face.' : '';
    onlineButton($('enroll-submit'), !!unsuitable.length);
    setError('enroll-error', ''); updateEnrollMode(); $('enroll-dialog').showModal();
  }

  function updateEnrollMode() {
    const existing = $('enroll-mode').value === 'existing';
    $('new-person-field').hidden = existing; $('existing-person-field').hidden = !existing;
    $('enroll-name').required = !existing; $('enroll-person').required = existing;
  }

  async function enroll(event) {
    event.preventDefault();
    if (!$('enroll-form').reportValidity()) return;
    await busy($('enroll-submit'), async () => {
      const payload = {capture_ids: state.enrollIds};
      if ($('enroll-mode').value === 'existing') {
        const person = state.snapshot.people.find((item) => item.id === $('enroll-person').value);
        if (!person) throw new Error('This person is no longer in the gallery. Choose another person.');
        if (person.templates + state.enrollIds.length > 20) throw new Error('A person can have up to 20 reference templates. This person already has ' + person.templates + '. Select fewer captures.');
        payload.person_id = person.id; payload.name = person.name;
      } else {
        payload.name = $('enroll-name').value.trim();
        if (!payload.name) throw new Error('Enter the person’s name.');
      }
      await api('enroll', payload);
      $('enroll-dialog').close(); state.selected.clear(); renderCaptures(); updateSelection();
      toast('Reference saved for ' + payload.name + '. The camera will compare new observations with the updated gallery.'); requestRefresh();
    }, 'enroll-error');
  }

  function openPerson(id) {
    const person = state.snapshot.people.find((item) => item.id === id);
    if (!person) return;
    state.personId = id; $('person-name').value = person.name;
    $('person-detail').textContent = integer(person.templates) + ' reference' + (person.templates === 1 ? '' : 's') + ' stored. Add references by selecting another face capture and choosing this person.';
    $('person-references').replaceChildren();
    if (person.portrait_url) $('person-references').append(image('portrait', person.id, 'Saved portrait for ' + person.name));
    onlineButton($('delete-person')); onlineButton($('rename-person')); setError('person-error', ''); $('person-dialog').showModal();
  }

  function confirm(title, message, label, action, kind = 'danger') {
    $('confirm-title').textContent = title; $('confirm-message').textContent = message; $('confirm-submit').textContent = label;
    $('confirm-submit').className = 'button ' + kind;
    state.confirmAction = action; onlineButton($('confirm-submit')); setError('confirm-error', ''); $('confirm-dialog').showModal();
  }

  async function confirmSubmit() {
    await busy($('confirm-submit'), async () => {
      if (state.confirmAction) await state.confirmAction();
      $('confirm-dialog').close(); state.confirmAction = null;
    }, 'confirm-error');
  }

  function downloadBlob(blob, filename) {
    const url = URL.createObjectURL(blob); const anchor = node('a'); anchor.href = url; anchor.download = filename;
    document.body.append(anchor); anchor.click(); anchor.remove(); setTimeout(() => URL.revokeObjectURL(url), 30000);
  }

  function exportEvents() {
    const fields = ['id', 'timestamp', 'type', 'person_name', 'person_id', 'detection_score', 'similarity', 'capture_id', 'axis_status', 'webhook_status', 'webhook_http_status'];
    // Defend against spreadsheet formula interpretation in operator-provided names.
    const cell = (value) => { let text = String(value ?? ''); if (/^[=+\-@\t\r\n]/.test(text)) text = "'" + text; return '"' + text.replaceAll('"', '""') + '"'; };
    const rows = [fields.map(cell).join(','), ...state.snapshot.events.map((event) => {
      const flat = {...event, axis_status: event.delivery?.axis?.status, webhook_status: event.delivery?.webhook?.status, webhook_http_status: event.delivery?.webhook?.http_status};
      return fields.map((field) => cell(flat[field])).join(',');
    })];
    downloadBlob(new Blob(['\ufeff' + rows.join('\r\n')], {type: 'text/csv;charset=utf-8'}), 'face-lab-recent-events-' + new Date().toISOString().slice(0, 10) + '.csv');
  }

  async function exportGallery() {
    await busy($('export-gallery'), async () => {
      const gallery = await api('gallery_export');
      downloadBlob(new Blob([JSON.stringify(gallery, null, 2)], {type: 'application/json'}), 'face-lab-private-gallery-' + new Date().toISOString().slice(0, 10) + '.json');
      toast('Gallery exported. This file contains private face references; keep it out of public repositories.');
    });
  }

  async function importGallery(event) {
    const file = event.target.files[0]; event.target.value = ''; if (!file) return;
    try {
      if (file.size > 64 * 1024 * 1024) throw new Error('The gallery file is larger than 64 MiB. Choose a Face Recognition Lab gallery export.');
      let gallery; try { gallery = JSON.parse(await file.text()); } catch (_) { throw new Error('This file is not valid JSON. Choose a gallery export.'); }
      if (!gallery || typeof gallery !== 'object' || Array.isArray(gallery)) throw new Error('Choose a valid gallery export.');
      confirm('Replace the face gallery?', 'Importing ' + file.name + ' replaces all registered people and face references on this camera. Export the current gallery first if you want to keep it. Capture history is separate.', 'Replace gallery', async () => {
        await api('gallery_import', {gallery}); toast('Gallery replaced. New observations will use the imported references.'); requestRefresh();
      });
    } catch (error) { toast(error.message, 'error'); }
  }

  function bind() {
    document.querySelector('.skip-link').addEventListener('click', (event) => { event.preventDefault(); $('main').focus(); });
    window.addEventListener('hashchange', navigate);
    $('reconnect-button').addEventListener('click', requestRefresh);
    document.addEventListener('visibilitychange', () => { if (!document.hidden) requestRefresh(); });
    $('pause-preview').addEventListener('change', () => {
      state.frameGeneration += 1;
      if ($('pause-preview').checked) { $('stream-status').textContent = 'PREVIEW PAUSED'; $('stream-status').className = 'tiny-badge'; }
      else { state.displayedSeq = null; if (state.snapshot) requestFrame(state.snapshot); }
    });
    document.querySelectorAll('[data-capture-filter]').forEach((button) => button.addEventListener('click', () => {
      state.captureFilter = button.dataset.captureFilter;
      document.querySelectorAll('[data-capture-filter]').forEach((item) => { const active = item === button; item.classList.toggle('active', active); item.setAttribute('aria-pressed', String(active)); });
      renderCaptures();
    }));
    $('people-search').addEventListener('input', renderPeople);
    $('register-selected').addEventListener('click', () => openEnrollment([...state.selected]));
    $('clear-selection').addEventListener('click', () => { state.selected.clear(); renderCaptures(); updateSelection(); });
    $('clear-captures').addEventListener('click', () => confirm('Clear capture history?', 'This deletes the camera’s saved face captures. Registered people and their saved references remain available.', 'Clear captures', async () => { await api('captures_clear', {}); state.selected.clear(); requestRefresh(); toast('Capture history cleared.'); }));
    $('clear-events').addEventListener('click', () => confirm('Clear event history?', 'This clears the application’s local event history. Events already sent to other systems are unaffected.', 'Clear events', async () => { await api('events_clear', {}); requestRefresh(); toast('Local event history cleared.'); }));
    $('export-events').addEventListener('click', exportEvents);
    $('export-gallery').addEventListener('click', exportGallery);
    $('import-gallery').addEventListener('click', () => $('gallery-file').click());
    $('gallery-file').addEventListener('change', importGallery);
    $('enroll-mode').addEventListener('change', updateEnrollMode);
    $('enroll-form').addEventListener('submit', enroll);
    $('person-form').addEventListener('submit', (event) => {
      event.preventDefault(); if (!$('person-form').reportValidity()) return;
      busy($('rename-person'), async () => {
        const name = $('person-name').value.trim(); if (!name) throw new Error('Enter the person’s name.');
        await api('person_update', {id: state.personId, name}); $('person-dialog').close(); toast('Person name updated.'); requestRefresh();
      }, 'person-error');
    });
    $('delete-person').addEventListener('click', () => {
      const id = state.personId; const person = state.snapshot.people.find((item) => item.id === id);
      confirm('Delete registered person?', 'Delete ' + (person?.name || 'this person') + ' and all of their references? Future observations will no longer match this entry.', 'Delete person', async () => { await api('person_delete', {id}); $('person-dialog').close(); toast('Person and references deleted.'); requestRefresh(); });
    });
    document.querySelectorAll('[data-close-dialog]').forEach((button) => button.addEventListener('click', () => $(button.dataset.closeDialog).close()));
    $('confirm-submit').addEventListener('click', confirmSubmit);
    $('settings-form').addEventListener('submit', saveSettings);
    $('discard-settings').addEventListener('click', () => { if (state.snapshot) fillSettings(state.snapshot.settings); });
    window.addEventListener('beforeunload', (event) => { if (state.settingsDirty) { event.preventDefault(); event.returnValue = ''; } });
  }

  buildSettings(); bind(); navigate(); poll();
})();
