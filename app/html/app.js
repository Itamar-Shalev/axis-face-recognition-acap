'use strict';

// All data stays on this camera unless an operator exports it or configures
// an integration. There are no external scripts, fonts, analytics or demo data.
(() => {
  const $ = (id) => document.getElementById(id);
  const state = {
    snapshot: null, connected: false, failures: 0, pollTimer: null,
    polling: false, repoll: false, view: 'live', captureFilter: 'all',
    selected: new Set(), enrollIds: [], personId: null, settingsDirty: false,
    profileWorking: false, profileDirty: false, photoGeneration: 0, photoUpload: null,
    groupEditId: null, groupsWorking: false,
    savedSettings: {}, frameLoading: false, requestedFrame: null,
    displayedSeq: null, frameUrl: null, frameGeneration: 0, frameController: null, frameExpires: 0, frameWarmup: false,
    lastReceived: 0, renderKeys: {}, confirmAction: null,
    mqtt: {working: false, connection: null, clientState: null, clientCheckedAt: null, config: null, configCheckedAt: null, clientVersion: null, eventVersion: null, error: ''},
  };
  const titles = {live: 'Live overview', captures: 'Face captures', people: 'Registered people', events: 'Recognition events', settings: 'Settings', diagnostics: 'Diagnostics'};
  const fieldDefinitions = [
    ['performance-fields', 'capture_resolution', 'Face image source', 'select', null, null, null, 'Auto attempts the highest available camera source up to 4K. Check the actual source in Diagnostics. The live video uses a separate stream.'],
    ['performance-fields', 'performance_profile', 'Performance profile', 'select', null, null, null, 'Adaptive profiles use measured processing time to limit load. Custom keeps your requested rate.'],
    ['performance-fields', 'tiling', 'Scan image tiles', 'checkbox', null, null, null, 'Scan a rotating region for smaller faces in addition to the full image. This adds detector work.'],
    ['performance-fields', 'pause_on_motion', 'Pause on camera movement', 'checkbox', null, null, null, 'Suppress recognition while large scene changes suggest camera movement.'],
    ['capture-quality-fields', 'crop_max_edge', 'Saved crop size (px)', 'number', 160, 1280, 1, 'Maximum edge length. Source detail and JPEG size limits can reduce the output.'],
    ['capture-quality-fields', 'crop_jpeg_quality', 'Face JPEG quality', 'number', 55, 95, 1, 'Higher quality uses more storage. Large photos may need extra compression.'],
    ['recognition-fields', 'lighting_mode', 'Lighting', 'select', null, null, null, 'Select automatic, daylight or infrared quality checks.'],
    ['recognition-fields', 'min_quality_score', 'Minimum quality score', 'number', 0, 100, 1, 'An additional quality gate from 0 to 100. Zero disables this gate.'],
    ['retention-fields', 'save_captures', 'Save face captures', 'checkbox', null, null, null, 'Turning this off leaves existing photos in place.'],
    ['retention-fields', 'save_events', 'Keep event history', 'checkbox', null, null, null, 'Controls local history only. Configured integrations can still receive events.'],
    ['performance-fields', 'detector_backend', 'Face detection processor', 'select', null, null, null, 'Auto tries the ARTPEC-9 DLPU and keeps CPU detection available. DLPU required pauses analysis if the accelerator cannot run. Recognition continues to use the existing SFace model on the CPU.'],
    ['performance-fields', 'analysis_fps', 'Requested analysis FPS', 'number', 1, 30, 1, 'Maximum analysis frames per second. Measured throughput depends on the camera and scene.'],
    ['performance-fields', 'cpu_threads', 'CPU threads', 'number', 1, 4, 1, 'Threads available to the face models. The camera limits this to its available CPUs. Other apps share these resources.'],
    ['performance-fields', 'detector_width', 'CPU detector input size', 'select', null, null, null, 'Longest side in pixels for CPU detection. A smaller input can miss smaller or more distant faces. The DLPU detector uses its fixed 640 × 384 input with padding.'],
    ['performance-fields', 'max_identity_faces', 'Faces compared per analysis frame', 'number', 1, 20, 1, 'Maximum faces sent to identity comparison in one analyzed frame. More faces add processing time.'],
    ['recognition-fields', 'detection_threshold', 'Minimum detection score', 'number', 0.5, 0.99, 0.01, 'A detector score from 0 to 1. Only scores at or above this value are considered.'],
    ['recognition-fields', 'match_threshold', 'Minimum similarity', 'number', 0.1, 0.99, 0.01, 'Cosine similarity required for a known identity. For example, 0.50 is displayed as a 50% similarity score; it is not a probability.'],
    ['recognition-fields', 'match_margin', 'Separation from next person', 'number', 0, 0.5, 0.01, 'Minimum difference between the best and second-best identity scores.'],
    ['recognition-fields', 'confirm_frames', 'Confirming observations', 'number', 1, 10, 1, 'Consecutive qualifying observations needed before accepting an identity.'],
    ['recognition-fields', 'min_face_pixels', 'Minimum face size', 'number', 40, 400, 1, 'Minimum face size in analysis-image pixels. Small faces lose useful detail.'],
    ['recognition-fields', 'min_eye_distance', 'Minimum eye spacing', 'number', 8, 160, 1, 'Minimum distance between detected eyes in analysis-image pixels.'],
    ['recognition-fields', 'min_blur', 'Minimum sharpness', 'number', 0, 1000, 1, 'Laplacian variance on a normalized 128 px grayscale face. Higher is sharper; this value is not a percentage.'],
    ['capture-quality-fields', 'capture_min_focus', 'Minimum capture focus', 'number', 0, 100, 1, 'Focus scores range from 0 to 100 and account for image noise. Start at 55. Increase it to reject more blur, or use 0 to disable this filter.'],
    ['capture-quality-fields', 'capture_min_detection_score', 'Capture detection score', 'number', 0.5, 0.99, 0.01, 'Minimum detector score for saved history. A higher value saves fewer uncertain detections. Recognition quality checks must also pass.'],
    ['capture-quality-fields', 'capture_min_face_pixels', 'Capture face size', 'number', 40, 400, 1, 'Minimum face size in analysis-image pixels for a saved capture. Larger faces retain more detail.'],
    ['capture-quality-fields', 'capture_min_eye_distance', 'Capture eye spacing', 'number', 8, 160, 1, 'Minimum distance between the eyes in analysis-image pixels. Helps exclude distant or heavily turned faces.'],
    ['capture-quality-fields', 'capture_min_sharpness', 'Capture sharpness', 'number', 0, 1000, 1, 'Minimum sharpness for saved history. Higher values reject more blurred images; this is a sharpness measure, not a percentage.'],
    ['capture-quality-fields', 'capture_confirm_frames', 'Clear observations before saving', 'number', 1, 10, 1, 'The camera favors the sharpest usable face in the burst. A larger count requires the face to stay visible longer.'],
    ['capture-quality-fields', 'capture_duplicate_seconds', 'Repeat capture cooldown', 'number', 0, 3600, 1, 'Minimum seconds between similar saved faces, including after brief tracking interruptions. Different people can still be saved. Set 0 to turn off this extra suppression.'],
    ['retention-fields', 'capture_interval_seconds', 'Capture interval per track', 'number', 2, 3600, 1, 'Minimum seconds between saved captures of the same tracked face.'],
    ['retention-fields', 'retention_days', 'Keep capture history for', 'number', 1, 90, 1, 'Maximum age in days. The oldest captures may be removed sooner when a capacity limit is reached.'],
    ['retention-fields', 'max_captures', 'Maximum saved captures', 'number', 50, 10000, 1, 'Oldest captures are removed first when the count limit is reached.'],
    ['retention-fields', 'max_storage_mb', 'Capture storage limit', 'number', 16, 1024, 1, 'Storage budget in MiB. The camera also reserves free space. Registered people and references do not expire with capture history.'],
    ['integration-fields', 'event_cooldown_seconds', 'Event cooldown', 'number', 1, 3600, 1, 'Minimum seconds between repeat identity events.'],
    ['integration-fields', 'axis_events_enabled', 'Publish AXIS events', 'checkbox', null, null, null, 'Expose application events to camera rules and the camera’s MQTT event publisher.'],
    ['integration-fields', 'webhook_enabled', 'Enable webhook delivery', 'checkbox', null, null, null, 'Send event JSON to your configured endpoint. HTTPS protects its contents in transit.'],
    ['integration-fields', 'webhook_url', 'Webhook URL', 'url', null, null, null, 'Use the endpoint of the application that should receive recognition events.'],
  ];

  // BEGIN ACCELERATION STATUS
  const localText = (en, he) => typeof globalThis.labText === 'function' ? globalThis.labText(en, he) : en;
  const advancedHelp = {
    capture_resolution: ['מקור תמונות הפנים', 'בחירה אוטומטית תנסה לקבל את מקור התמונה הגבוה ביותר עד 4K. הרזולוציה בפועל מוצגת במסך האבחון. הווידאו החי נפרד.'],
    performance_profile: ['פרופיל ביצועים', 'הפרופילים מתאימים את קצב העיבוד לזמן שנמדד. במצב ידני נשמר קצב הבקשה שהוגדר.'],
    tiling: ['סריקה לפי אזורים', 'סריקה נוספת של חלק מהתמונה בכל פעם לאיתור פנים קטנות. היא מגדילה את עומס העיבוד.'],
    pause_on_motion: ['השהיה בתנועת מצלמה', 'השהיית זיהוי בשינוי גדול בתמונה שעשוי להצביע על תנועת המצלמה.'],
    crop_max_edge: ['גודל חיתוך מרבי בפיקסלים', 'אורך הצלע המרבי. רמת הפירוט ומגבלת הקובץ עשויות להקטין את התמונה.'],
    crop_jpeg_quality: ['איכות JPEG של הפנים', 'איכות גבוהה צורכת יותר נפח. תמונה גדולה עשויה לעבור דחיסה נוספת.'],
    lighting_mode: ['תאורה', 'בדיקות איכות במצב אוטומטי, אור יום או אינפרה אדום.'],
    min_quality_score: ['ציון איכות מזערי', 'סינון נוסף לפי איכות בין 0 ל־100. הערך 0 משבית את הסינון הנוסף.'],
    save_captures: ['שמירת תמונות פנים', 'כיבוי השמירה משאיר תמונות קיימות במקומן.'],
    save_events: ['שמירת היסטוריית אירועים', 'שולט בהיסטוריה המקומית בלבד. יעדים חיצוניים שהוגדרו עדיין יכולים לקבל אירועים.'],
  };
  const advancedChoices = {
    capture_resolution: [['auto', localText('Auto · highest up to 4K', 'אוטומטי עד 4K')], ['3840x2160', '4K UHD · 3840 × 2160'], ['2560x1440', 'QHD · 2560 × 1440'], ['1920x1080', 'Full HD · 1920 × 1080'], ['1280x720', 'HD · 1280 × 720']],
    performance_profile: [['eco', localText('Eco', 'חיסכון')], ['balanced', localText('Balanced', 'מאוזן')], ['performance', localText('Max performance', 'ביצועים מרביים')], ['quality', localText('Max quality', 'איכות מרבית')], ['custom', localText('Custom', 'ידני')]],
    lighting_mode: [['auto', localText('Automatic', 'אוטומטי')], ['day', localText('Daylight', 'אור יום')], ['ir', localText('Infrared', 'אינפרה אדום')]],
  };
  // Requested configuration never establishes that a hardware backend is active.
  // Only the exact backend reported after a successful device job may do that.
  const detectorChoices = [['auto', 'Auto · DLPU with CPU fallback'], ['cpu', 'CPU'], ['dlpu', 'DLPU required']];

  function accelerationPresentation(acceleration, legacyBackend = '') {
    const info = acceleration && typeof acceleration === 'object' ? acceleration : {};
    const stateName = typeof info.state === 'string' ? info.state : '';
    const active = typeof info.detector_backend === 'string' ? info.detector_backend : '';
    const detectorNames = {'opencv-cpu': 'CPU · OpenCV', 'a9-dlpu-tflite': 'ARTPEC-9 DLPU', 'armnn-cpu-tflite': 'CPU · Arm NN', none: 'Not running'};
    const detector = active === 'a9-dlpu-tflite' && stateName !== 'ready' ? 'DLPU · not ready' : detectorNames[active] || (legacyBackend === 'CPU' ? 'CPU · OpenCV' : 'Not reported');
    const recognition = info.recognition_backend === 'opencv-cpu' || legacyBackend === 'CPU' ? 'CPU · SFace' : 'Not reported';
    const dlpuActive = active === 'a9-dlpu-tflite' && stateName === 'ready';
    let badge = 'Awaiting processor status', tone = 'muted', notice = '';
    if (dlpuActive) { badge = 'DLPU active'; tone = 'ready'; }
    else if (stateName === 'loading' || stateName === 'warming') {
      badge = 'Preparing DLPU'; tone = 'loading';
      notice = 'The camera is loading and compiling the detector. The first load can take several minutes. ' + (active === 'opencv-cpu' ? 'CPU detection continues during preparation.' : 'Face analysis will begin when preparation completes.') + ' Live camera video is independent.';
    } else if (stateName === 'fallback') {
      badge = active === 'opencv-cpu' ? 'CPU fallback' : 'DLPU unavailable'; tone = 'warning';
      notice = active === 'opencv-cpu' ? 'Face detection is running on the CPU. ' : 'Face analysis is waiting for an available detector. ';
      if (info.available === false) notice += 'No calibrated DLPU detector is installed. ';
    } else if (stateName === 'failed') {
      badge = 'DLPU unavailable'; tone = 'error';
      notice = 'DLPU required is selected, so face analysis is paused. Select Auto or CPU to resume CPU detection. Live camera video remains independent.';
    } else if (active === 'opencv-cpu' || active === 'armnn-cpu-tflite' || legacyBackend === 'CPU') {
      badge = 'CPU analysis'; tone = 'muted';
    } else if (active === 'none') {
      badge = 'Analysis paused'; tone = 'warning';
    }
    const error = typeof info.error === 'string' ? info.error.slice(0, 1500).trim() : '';
    if (error) notice = (notice ? notice.trim() + ' ' : '') + error;
    const elapsed = (value) => typeof value === 'number' && Number.isFinite(value) && value >= 0 ? value : null;
    const loadMs = elapsed(info.load_ms);
    const jobMs = dlpuActive ? elapsed(info.inference_ms) : null;
    return {
      badge, tone, notice: notice.trim(), detector, recognition, dlpuActive,
      model: typeof info.model_name === 'string' && info.model_name ? info.model_name.slice(0, 240) : 'No DLPU model reported',
      hash: typeof info.model_sha256 === 'string' && /^[a-f0-9]{64}$/i.test(info.model_sha256) ? info.model_sha256 : '',
      calibration: typeof info.model_calibration === 'string' ? info.model_calibration.slice(0, 240) : '',
      load: loadMs === null ? 'Not measured' : (loadMs / 1000).toFixed(2) + ' s',
      job: jobMs === null ? 'Not measured' : jobMs.toFixed(2) + ' ms',
    };
  }

  function renderAcceleration(acceleration, legacyBackend) {
    const view = accelerationPresentation(acceleration, legacyBackend);
    for (const prefix of ['live-', '']) {
      $(prefix + 'detection-backend').textContent = view.detector;
      $(prefix + 'recognition-backend').textContent = view.recognition;
      const badge = $(prefix + 'acceleration-badge');
      badge.textContent = view.badge; badge.className = 'acceleration-badge ' + view.tone;
      const notice = $(prefix + 'acceleration-notice');
      notice.textContent = view.notice; notice.hidden = !view.notice;
    }
    $('acceleration-model').textContent = view.model;
    $('acceleration-model-hash').textContent = view.hash ? 'SHA-256 ' + view.hash : '';
    $('acceleration-model-hash').hidden = !view.hash;
    $('acceleration-calibration').textContent = view.calibration ? 'Calibration: ' + view.calibration : '';
    $('acceleration-calibration').hidden = !view.calibration;
    $('acceleration-load-time').textContent = view.load;
    $('acceleration-job-time').textContent = view.job;
    return view;
  }

  function readSettingValue(key, type, input) {
    if (Object.hasOwn(advancedChoices, key)) return input.value;
    if (key === 'detector_backend') {
      if (!detectorChoices.some(([value]) => value === input.value)) throw new Error('Choose a supported face detection processor.');
      return input.value;
    }
    return type === 'checkbox' ? input.checked : type === 'number' || type === 'select' ? Number(input.value) : input.value.trim();
  }

  function updateBackendHint() {
    const selected = $('setting-detector_backend').value;
    const hint = $('acceleration-choice-help');
    hint.hidden = selected !== 'dlpu';
    hint.textContent = selected === 'dlpu' ? 'DLPU required stops face analysis if no compatible detector can run. Choose Auto to keep CPU fallback available.' : '';
  }
  // END ACCELERATION STATUS

  // BEGIN PREVIEW TRANSPORT
  const previewText = (en, he) => globalThis.labText?.(en, he) ?? en;
  const previewSize = (size) => {
    const dimensions = size.replace('x', ' × ');
    return previewText(dimensions, '\u2066' + dimensions + '\u2069');
  };
  // VAPIX HTTP video uses camera authentication and never passes through the
  // inference worker. MJPEG is a bounded fallback for devices/browsers without
  // MP4-over-HTTP playback. Only the most recent decoded JPEG is displayed.
  class MjpegParser {
    constructor(contentType, onFrame, highResolution = false) {
      this.frameLimit = (highResolution ? 8 : 2) * 1024 * 1024;
      this.partial = null; this.offset = 0;
      const match = /boundary=(?:"([^"\r\n]+)"|([^;\s]+))/i.exec(contentType || '');
      const boundary = match && (match[1] || match[2]);
      if (!/^multipart\/x-mixed-replace\b/i.test(contentType || '') || !boundary || boundary.length > 200) throw new Error('The camera did not return an MJPEG stream.');
      this.boundary = new TextEncoder().encode('--' + boundary);
      this.buffer = new Uint8Array(0); this.length = null; this.onFrame = onFrame; this.ended = false;
    }
    find(bytes) {
      outer: for (let i = 0; i <= this.buffer.length - bytes.length; i += 1) {
        for (let j = 0; j < bytes.length; j += 1) if (this.buffer[i + j] !== bytes[j]) continue outer;
        return i;
      }
      return -1;
    }
    push(chunk) {
      if (this.ended) return;
      if (this.buffer.length + chunk.length > this.frameLimit + 2 * 1024 * 1024) throw new Error('The camera MJPEG frame exceeds the preview limit.');
      if (this.buffer.length) {
        const combined = new Uint8Array(this.buffer.length + chunk.length);
        combined.set(this.buffer); combined.set(chunk, this.buffer.length); this.buffer = combined;
      } else this.buffer = chunk;
      const separator = new Uint8Array([13, 10, 13, 10]);
      while (this.buffer.length) {
        if (this.length !== null) {
          // Fill one bounded frame in-place. Reallocating a 4K JPEG for each
          // network chunk quickly becomes more expensive than decoding it.
          const take = Math.min(this.length - this.offset, this.buffer.length);
          this.partial.set(this.buffer.subarray(0, take), this.offset);
          this.offset += take; this.buffer = this.buffer.subarray(take);
          if (this.offset < this.length) return;
          const frame = this.partial;
          this.partial = null; this.offset = 0; this.length = null;
          if (frame[0] !== 0xff || frame[1] !== 0xd8 || frame[frame.length - 2] !== 0xff || frame[frame.length - 1] !== 0xd9) throw new Error('The camera returned an invalid preview image.');
          this.onFrame(frame);
          continue;
        }
        const boundaryAt = this.find(this.boundary);
        if (boundaryAt < 0) {
          if (this.buffer.length > 8192) throw new Error('The camera returned invalid MJPEG headers.');
          return;
        }
        if (boundaryAt > 0) this.buffer = this.buffer.slice(boundaryAt);
        if (this.buffer.length < this.boundary.length + 2) return;
        if (this.buffer[this.boundary.length] === 45 && this.buffer[this.boundary.length + 1] === 45) { this.ended = true; return; }
        const headerEnd = this.find(separator);
        if (headerEnd < 0) {
          if (this.buffer.length > 8192) throw new Error('The camera returned oversized MJPEG headers.');
          return;
        }
        const headers = new TextDecoder().decode(this.buffer.slice(this.boundary.length, headerEnd));
        const lengths = [...headers.matchAll(/^Content-Length:\s*(\d+)\s*$/gim)];
        const length = lengths.length === 1 ? Number(lengths[0][1]) : 0;
        if (!/^Content-Type:\s*image\/jpeg\s*$/im.test(headers) || !Number.isSafeInteger(length) || length < 4 || length > this.frameLimit) throw new Error('The camera returned unsupported MJPEG frame headers.');
        this.length = length; this.partial = new Uint8Array(length); this.buffer = this.buffer.subarray(headerEnd + 4);
      }
    }
  }

  class CameraPreview {
    constructor(video, image, update) {
      this.video = video; this.image = image; this.update = update;
      this.active = false; this.key = ''; this.generation = 0; this.retryCount = 0;
      this.frameUrl = null; this.controller = null; this.watch = null; this.retryTimer = null; this.frameCallback = null;
    }
    start(mode, resolution, requestedFps = '25', alternatives) {
      const safeMode = mode === 'mjpeg' ? 'mjpeg' : 'auto';
      const safeFps = ['0', '1', '5', '10', '15', '25', '30', '50', '60'].includes(String(requestedFps)) ? String(requestedFps) : '25';
      const valid = (size) => {
        if (typeof size !== 'string' || !/^[1-9]\d{1,3}x[1-9]\d{1,3}$/.test(size)) return false;
        const [w, h] = size.split('x').map(Number);
        return Math.max(w, h) <= 4096 && Math.min(w, h) <= 3072;
      };
      const requested = valid(resolution) ? resolution : '1280x720';
      const first = {transport: safeMode === 'mjpeg' ? 'mjpeg' : 'h264', resolution: requested};
      const fallback = Array.isArray(alternatives) ? alternatives : [{transport: 'mjpeg', resolution: requested}];
      const plan = [first];
      for (const step of fallback.slice(0, 5)) {
        if (!valid(step?.resolution) || !(step.transport === 'mjpeg' || (safeMode === 'auto' && step.transport === 'h264'))) continue;
        if (!plan.some((item) => item.transport === step.transport && item.resolution === step.resolution))
          plan.push({transport: step.transport, resolution: step.resolution});
      }
      const key = JSON.stringify([safeFps, plan]);
      if (this.active && this.key === key) return;
      this.stop(); this.active = true; this.key = key; this.mode = safeMode; this.retryCount = 0;
      this.requested = requested; this.fps = safeFps; this.plan = plan;
      this.attempt(0);
    }
    stop() {
      this.active = false; this.key = ''; clearTimeout(this.retryTimer); this.retryTimer = null;
      this.release();
    }
    release() {
      this.generation += 1; clearInterval(this.watch); this.watch = null;
      if (this.controller) this.controller.abort(); this.controller = null;
      if (this.frameCallback !== null && this.video.cancelVideoFrameCallback) this.video.cancelVideoFrameCallback(this.frameCallback);
      this.frameCallback = null;
      this.video.onloadeddata = null; this.video.onerror = null; this.video.onended = null;
      this.video.pause(); this.video.removeAttribute('src'); this.video.load(); this.video.hidden = true;
      this.image.hidden = true; this.image.removeAttribute('src');
      if (this.frameUrl) URL.revokeObjectURL(this.frameUrl); this.frameUrl = null;
    }
    current(generation) { return this.active && this.generation === generation; }
    detail(fps) {
      const t = previewText;
      const source = this.transport === 'h264' ? 'H.264' : this.mode === 'auto' ? t('Camera MJPEG fallback', 'שידור חלופי MJPEG') : 'MJPEG';
      const parts = [source, t('requested ', 'בקשה ') + previewSize(this.requested),
        this.fps === '0' ? t('camera maximum FPS requested', 'קצב מרבי') : t('up to ' + this.fps + ' FPS requested', 'עד ' + this.fps + ' FPS')];
      if (this.resolution !== this.requested) parts.push(t('fallback ', 'חלופה ') + previewSize(this.resolution));
      if (this.lastFrameAt && this.width && this.height) {
        const actual = this.width + 'x' + this.height;
        parts.push(t('received ', 'התקבל ') + previewSize(actual) + (actual === '3840x2160' ? ' (4K UHD)' : ''));
      }
      if (fps !== null) parts.push(fps.toFixed(1) + (this.transport === 'mjpeg' ? t(' FPS decoded', ' FPS בפענוח') : t(' FPS displayed', ' FPS בתצוגה')));
      else if (this.transport === 'h264' && !this.video.requestVideoFrameCallback) parts.push(t('displayed FPS unavailable in this browser', 'הדפדפן אינו מדווח על קצב התצוגה'));
      if (this.transport === 'mjpeg') parts.push(t('higher network use', 'צריכת רשת מוגברת'));
      return parts.join(' · ');
    }
    attempt(index, reason = '') {
      if (!this.active) return;
      const {transport, resolution} = this.plan[index];
      this.index = index; this.resolution = resolution; this.width = this.height = 0;
      this.release(); this.transport = transport; this.startedAt = Date.now(); this.lastFrameAt = 0;
      this.frames = 0; this.measuredFrames = 0; this.measuredAt = this.startedAt; this.lastVideoTime = -1;
      const generation = this.generation;
      this.update('connecting', this.detail(null), reason || previewText('Opening the camera’s video stream.', 'פתיחת שידור המצלמה.'));
      this.watch = setInterval(() => {
        if (!this.current(generation)) return;
        const now = Date.now();
        if (transport === 'h264' && !this.video.requestVideoFrameCallback && this.video.readyState >= 2 && this.video.videoWidth && this.video.currentTime !== this.lastVideoTime) {
          this.lastVideoTime = this.video.currentTime;
          this.arrived(generation);
        }
        if (transport === 'h264' && this.video.readyState >= 2 && this.lastFrameAt) {
          // Keep a delayed browser from accumulating an ever-growing live buffer.
          try {
            const buffered = this.video.buffered;
            if (buffered.length) {
              const range = buffered.length - 1, end = buffered.end(range);
              if (Number.isFinite(end) && end - this.video.currentTime > 2) this.video.currentTime = Math.max(buffered.start(range), end - 0.3);
            }
          } catch (_) { /* the live range may no longer be seekable */ }
        }
        if ((!this.lastFrameAt && now - this.startedAt > 10000) || (this.lastFrameAt && now - this.lastFrameAt > 8000)) {
          this.failed(generation, previewText('No recent video frames arrived.', 'לא התקבלה תמונה עדכנית.')); return;
        }
        if (this.lastFrameAt && now - this.measuredAt >= 1000) {
          const canMeasure = transport === 'mjpeg' || !!this.video.requestVideoFrameCallback;
          const fps = canMeasure ? Math.max(0, this.frames - this.measuredFrames) * 1000 / (now - this.measuredAt) : null;
          this.measuredFrames = this.frames; this.measuredAt = now;
          this.update(now - this.lastFrameAt > 2000 ? 'buffering' : 'live', this.detail(fps), previewText('Waiting for the camera video to resume.', 'ממתין לחידוש השידור.'), fps);
        }
      }, 1000);
      if (transport === 'h264') this.h264(generation); else this.mjpeg(generation);
    }
    show() {
      this.video.hidden = this.transport !== 'h264'; this.image.hidden = this.transport !== 'mjpeg';
    }
    arrived(generation) {
      if (!this.current(generation)) return;
      if (this.transport === 'h264') { this.width = this.video.videoWidth; this.height = this.video.videoHeight; }
      const first = !this.lastFrameAt; this.lastFrameAt = Date.now(); this.frames += 1; this.retryCount = 0;
      this.show(); if (first) this.update('live', this.detail(null), '');
    }
    h264(generation) {
      const video = this.video;
      const url = new URL('/axis-cgi/media.cgi', location.origin);
      for (const [key, value] of Object.entries({container: 'mp4', videocodec: 'h264', audio: '0', resolution: this.resolution, fps: this.fps, videozfpsmode: 'fixed'})) url.searchParams.set(key, value);
      video.muted = true;
      video.onloadeddata = () => {
        if (!this.current(generation) || video.readyState < 2 || !video.videoWidth) return;
        // A display:none video may not submit frames to the compositor, so it
        // cannot supply requestVideoFrameCallback. Reveal the decoded video
        // under the connecting overlay; LIVE still waits for its first callback.
        video.hidden = false;
        if (!video.requestVideoFrameCallback) this.arrived(generation);
      };
      video.onerror = () => this.failed(generation, previewText('H.264 playback was not available from this camera or browser.', 'המצלמה או הדפדפן לא הצליחו להפעיל את שידור H.264.'));
      video.onended = () => this.failed(generation, 'The camera video stream ended.');
      if (video.requestVideoFrameCallback) {
        const next = () => {
          if (!this.current(generation)) return;
          this.arrived(generation); this.frameCallback = video.requestVideoFrameCallback(next);
        };
        this.frameCallback = video.requestVideoFrameCallback(next);
      }
      video.src = url.href;
      const playing = video.play();
      if (playing?.catch) playing.catch(() => this.failed(generation, previewText('The browser could not start H.264 playback.', 'הדפדפן לא הצליח להפעיל שידור H.264.')));
    }
    async mjpeg(generation) {
      this.controller = new AbortController();
      const controller = this.controller;
      let reader;
      let pending = null, decoding = false;
      const decodeLatest = async () => {
        if (decoding || !pending || !this.current(generation)) return;
        decoding = true;
        const frame = pending; pending = null;
        const url = URL.createObjectURL(new Blob([frame], {type: 'image/jpeg'}));
        let keep = false;
        try {
          const decoded = new Image(); decoded.src = url; await decoded.decode();
          if (!this.current(generation)) return;
          this.width = decoded.naturalWidth; this.height = decoded.naturalHeight;
          const previous = this.frameUrl; this.frameUrl = url; this.image.src = url; keep = true;
          if (previous) URL.revokeObjectURL(previous);
          this.arrived(generation);
        } catch (_) { this.failed(generation, previewText('A camera video frame could not be decoded.', 'לא ניתן לפענח תמונה מהמצלמה.')); }
        finally { if (!keep) URL.revokeObjectURL(url); decoding = false; if (pending && this.current(generation)) decodeLatest(); }
      };
      try {
        const url = new URL('/axis-cgi/mjpg/video.cgi', location.origin);
        for (const [key, value] of Object.entries({resolution: this.resolution, fps: this.fps, compression: '35'})) url.searchParams.set(key, value);
        const response = await fetch(url, {credentials: 'same-origin', cache: 'no-store', signal: controller.signal});
        if (!this.current(generation)) return;
        if (response.status === 401 || response.status === 403) {
          this.failed(generation, previewText('Sign in to the camera, then reconnect video.', 'התחברו למצלמה וחדשו את השידור.'), false); return;
        }
        if (!response.ok) throw new Error('Camera video returned HTTP ' + response.status + '.');
        if (!response.body?.getReader) throw new Error('This browser cannot read the camera’s compatibility stream.');
        const [width, height] = this.resolution.split('x').map(Number);
        const parser = new MjpegParser(response.headers.get('Content-Type'), (frame) => { pending = frame; decodeLatest(); }, width * height > 1920 * 1080);
        reader = response.body.getReader();
        while (this.current(generation)) {
          const result = await reader.read();
          if (result.done) throw new Error('The camera video stream ended.');
          parser.push(result.value);
          if (parser.ended) throw new Error('The camera video stream ended.');
        }
      } catch (error) { if (error.name !== 'AbortError') this.failed(generation, error.message || 'Camera video could not be opened.'); }
      finally { if (reader) { try { await reader.cancel(); } catch (_) { /* connection already closed */ } } }
    }
    failed(generation, message, allowFallback = true) {
      if (!this.current(generation)) return;
      const next = this.plan[this.index + 1];
      if (allowFallback && next) {
        this.attempt(this.index + 1, message + ' Trying ' + next.transport.toUpperCase() + ' at ' + next.resolution + '.'); return;
      }
      this.lastFrameAt = 0;
      this.release(); this.retryCount += 1;
      const delay = Math.min(15000, 2000 * 2 ** Math.min(this.retryCount - 1, 3));
      this.update('offline', this.detail(null), message + ' Retrying in ' + Math.round(delay / 1000) + ' seconds.');
      this.retryTimer = setTimeout(() => { this.retryTimer = null; if (this.active) this.attempt(0); }, delay);
    }
  }
  // END PREVIEW TRANSPORT

  function showVideoSpeed(fps, detail) {
    $('metric-video-fps').textContent = Number.isFinite(fps) ? fps.toFixed(1) : '—';
    $('metric-video-detail').textContent = detail;
  }

  const cameraPreview = new CameraPreview($('native-video'), $('live-image'), (status, detail, message, fps) => {
    if (isAnalysisView()) return;
    const transport = cameraPreview.transport === 'h264' ? previewText('H.264 displayed', 'תצוגת H.264') : previewText('MJPEG decoded', 'פענוח MJPEG');
    showVideoSpeed(status === 'live' ? fps : null, status === 'live' ?
      (fps === null ? previewText('Rate unavailable', 'הקצב אינו זמין') : transport) :
      previewText('Waiting for video', 'בהמתנה לווידאו'));
    $('stream-status').textContent = previewText(
      {connecting: 'CONNECTING', live: 'LIVE VIDEO', buffering: 'BUFFERING', offline: 'RETRYING'}[status],
      {connecting: 'מתחבר', live: 'שידור חי', buffering: 'טוען וידאו', offline: 'מנסה שוב'}[status]);
    $('stream-status').className = 'tiny-badge ' + (status === 'live' ? 'live' : 'offline');
    $('preview-detail').textContent = detail;
    if (cameraPreview.width && cameraPreview.height) {
      $('video-stage').style.aspectRatio = cameraPreview.width + ' / ' + cameraPreview.height;
    }
    $('video-empty').hidden = status === 'live' || status === 'buffering';
    $('video-empty-title').textContent = status === 'offline' ? previewText('Camera video unavailable', 'השידור אינו זמין') : previewText('Connecting to camera video', 'מתחבר לשידור המצלמה');
    $('video-empty-description').textContent = message;
  });

  function isAnalysisView() { return $('preview-mode').value === 'analysis'; }

  function cancelAnalysisFrame() {
    state.frameGeneration += 1; state.requestedFrame = null; state.displayedSeq = null;
    state.frameExpires = 0; state.frameWarmup = false;
    if (state.frameController) state.frameController.abort();
    state.frameController = null;
    if (state.frameUrl) URL.revokeObjectURL(state.frameUrl); state.frameUrl = null;
    $('face-overlays').replaceChildren();
  }

  function syncPreview(restart = false) {
    const analysis = isAnalysisView();
    $('preview-resolution').disabled = analysis || !!state.previewDiscovering;
    if ($('preview-fps')) $('preview-fps').disabled = analysis;
    const enabled = state.view === 'live' && !document.hidden && !$('pause-preview').checked && !document.documentElement.classList.contains('private-mode');
    if (restart || !enabled || !analysis) cancelAnalysisFrame();
    if (restart || !enabled || (analysis && cameraPreview.active)) cameraPreview.stop();
    if (!enabled) {
      showVideoSpeed(null, previewText('Video paused', 'הווידאו מושהה'));
      $('live-image').hidden = true; $('video-empty').hidden = false;
      $('stream-status').textContent = $('pause-preview').checked ? previewText('PREVIEW PAUSED', 'התצוגה מושהית') : previewText('PREVIEW STOPPED', 'התצוגה הופסקה');
      $('stream-status').className = 'tiny-badge';
      $('video-empty-title').textContent = previewText('Preview paused', 'התצוגה מושהית');
      $('video-empty-description').textContent = previewText('Resume the preview to open the camera video stream.', 'חדשו את התצוגה לצפייה במצלמה.');
      $('preview-detail').textContent = previewText('The preview connection is closed. Analysis on the camera continues.', 'שידור הווידאו נסגר. ניתוח הפנים במצלמה ממשיך.');
      return;
    }
    if (restart || (!state.frameUrl && !cameraPreview.active)) $('video-stage').style.aspectRatio = '16 / 9';
    if (analysis) {
      showVideoSpeed(null, previewText('Analyzed frames', 'תמונות מנותחות'));
      $('preview-help').textContent = previewText('This view requests JPEGs with matching boxes. Switch to smooth video to stop requesting JPEGs and free processing time.', 'בתצוגה זו המצלמה מקודדת תמונות JPEG עם מסגרות תואמות. מעבר לווידאו רציף מפסיק את בקשות הקידוד ומפנה זמן עיבוד.');
      if (!state.frameUrl) {
        $('live-face-list').replaceChildren();
        $('frame-timestamp').textContent = previewText('Waiting for analysis', 'ממתין לניתוח');
      }
      $('preview-detail').textContent = previewText('Analyzed images · exact frame and detection boxes · not the smooth camera stream', 'תמונות מנותחות עם מסגרות תואמות');
      $('stream-status').textContent = previewText('WAITING FOR ANALYSIS', 'ממתין לניתוח'); $('stream-status').className = 'tiny-badge';
      $('video-empty').hidden = !!state.frameUrl;
      $('video-empty-title').textContent = previewText('Waiting for an analyzed frame', 'ממתין לתמונה מנותחת');
      $('video-empty-description').textContent = previewText('The preview will update when the analysis engine produces a frame.', 'התצוגה תתעדכן עם קבלת תוצאות הניתוח.');
      if (state.snapshot) requestFrame(state.snapshot);
    } else {
      $('preview-help').textContent = previewText('Video runs independently of recognition. Any boxes drawn by the camera update at analysis speed. Select Analyzed frames + boxes to inspect the exact frame behind a result.', 'הווידאו והזיהוי פועלים בקצב נפרד. לבדיקת תוצאה בתמונה המקורית עם מסגרות תואמות, בחרו בתצוגת תמונות מנותחות.');
      if (state.previewDiscovering) {
        $('video-empty').hidden = false;
        showVideoSpeed(null, previewText('Waiting for video', 'בהמתנה לווידאו'));
        $('video-empty-title').textContent = previewText('Reading camera capabilities', 'בדיקת יכולות המצלמה');
        $('preview-detail').textContent = previewText('Looking up supported video resolutions.', 'איתור רזולוציות הווידאו הנתמכות.');
        return;
      }
      const plan = state.previewPlan?.() || {resolution: $('preview-resolution').value};
      cameraPreview.start($('preview-mode').value, plan.resolution, $('preview-fps')?.value, plan.alternatives);
      if (state.snapshot && state.connected) renderOverlays(state.snapshot.faces, false);
    }
  }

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

  // BEGIN API TRANSPORT
  function apiUrl(operation, params = {}) {
    const url = new URL('api.cgi', location.href);
    url.searchParams.set('op', operation);
    for (const [key, value] of Object.entries(params)) url.searchParams.set(key, String(value));
    return url;
  }

  async function api(operation, payload, params = {}) {
    const mutation = payload !== undefined;
    const controller = new AbortController();
    // One deadline covers the handshake and the write. A failed or interrupted
    // mutation is never replayed automatically: it may already have committed.
    const timeout = setTimeout(() => controller.abort(), mutation ? 30000 : 10000);
    try {
      const headers = {'Accept': 'application/json'};
      if (mutation) {
        // Obtain a fresh capability from this authenticated API for each write.
        // It stays in this call only, never in a URL, persistent storage or log.
        // Do not infer the public HTTPS origin from FastCGI's internal metadata.
        const sessionResponse = await fetch(apiUrl('session'), {
          method: 'GET', credentials: 'same-origin', mode: 'same-origin',
          redirect: 'error', cache: 'no-store', signal: controller.signal,
          headers: {'Accept': 'application/json'},
        });
        if (sessionResponse.status === 401 || sessionResponse.status === 403) {
          throw new Error('Camera administrator access is required to save changes. Sign in to the camera and reopen this application.');
        }
        if (sessionResponse.status === 404) {
          throw new Error('The running application does not provide a write session. Confirm the latest version is running, then refresh this page with Ctrl+F5.');
        }
        if (!sessionResponse.ok) {
          throw new Error('Could not start a write session (HTTP ' + sessionResponse.status + '). Check that the application is running, then try again.');
        }
        let session;
        try { session = await sessionResponse.json(); } catch (error) {
          if (error.name === 'AbortError') throw error;
          throw new Error('Could not establish a write session. Refresh this page with Ctrl+F5 and try again.');
        }
        if (!session || typeof session !== 'object' || Array.isArray(session) || session.ok !== true || typeof session.csrf_token !== 'string' || !/^[0-9a-f]{64}$/.test(session.csrf_token)) {
          throw new Error('Could not establish a write session. Refresh this page with Ctrl+F5 and try again.');
        }
        // A timeout may occur just as a completed JSON response is delivered.
        if (controller.signal.aborted) throw Object.assign(new Error('Request aborted'), {name: 'AbortError'});
        headers['Content-Type'] = 'application/json';
        headers['X-FaceLab-Request'] = '1';
        headers['X-FaceLab-CSRF'] = session.csrf_token;
      }
      const response = await fetch(apiUrl(operation, params), {
        method: mutation ? 'POST' : 'GET',
        credentials: 'same-origin', mode: 'same-origin', redirect: 'error',
        cache: 'no-store', signal: controller.signal, headers,
        body: mutation ? JSON.stringify(payload) : undefined,
      });
      let data;
      try { data = await response.json(); } catch (error) {
        if (error.name === 'AbortError') throw error;
        if (response.status === 401 || response.status === 403) throw new Error('Camera authentication is required. Sign in to the camera and reopen this application.');
        throw new Error('The camera returned an unexpected response (HTTP ' + response.status + '). Check that the application is running.');
      }
      if (!data || typeof data !== 'object' || Array.isArray(data)) throw new Error('The camera returned an unexpected API response. Check that the application is running.');
      if (mutation && response.status === 403 && data.error === 'write_session_required') {
        throw new Error('The write session expired or was rejected. Refresh this page with Ctrl+F5 and try again.');
      }
      if (!response.ok || data.ok === false) throw Object.assign(new Error(data.message || 'The camera could not complete this request (HTTP ' + response.status + ').'), {code: data.error});
      return data;
    } catch (error) {
      if (error.name === 'AbortError') throw new Error(mutation ? 'The camera did not respond in time. Check whether the change was saved before trying again.' : 'The camera did not respond in time. Please try again.');
      if (error instanceof TypeError) throw new Error(mutation ? 'The connection was interrupted. Check whether the change was saved before trying again.' : 'Could not reach the application. Check your connection and the camera’s Apps page.');
      throw error;
    } finally { clearTimeout(timeout); }
  }
  // END API TRANSPORT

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
    if (face.state === 'recognized') return face.name || localText('Known person', 'אדם מוכר');
    if (face.state === 'pending') return localText('Confirming', 'ממתין לאישור');
    if (face.state === 'ambiguous') return localText('Ambiguous match', 'התאמה לא חד־משמעית');
    if (face.state === 'low_quality') return localText('Quality check', 'בדיקת איכות');
    return localText('Unknown', 'לא מוכר');
  }

  function faceClass(face) {
    return face.state === 'recognized' ? 'known' : ['low_quality', 'pending', 'ambiguous'].includes(face.state) ? 'quality' : 'unknown';
  }

  function qualityReasons(capture) {
    return Array.isArray(capture.quality?.reasons) ? capture.quality.reasons.filter((value) => typeof value === 'string') : [];
  }

  function eligible(capture) {
    return capture.eligible === true && capture.state !== 'low_quality' && qualityReasons(capture).length === 0;
  }

  function enrollmentReasons(capture) {
    const descriptions = {
      low_detection_score: 'The detector score is below the configured minimum.',
      face_too_small: 'The face is too small. Move closer or zoom in.',
      eyes_too_close: 'There are too few pixels between the eyes. Move closer or face the camera.',
      image_blurred: 'The face is blurred. Check focus, lighting, and motion.',
      face_clipped: 'The face extends outside the image. Keep the whole face in view.',
      landmarks_clipped: 'Facial landmarks extend outside the image. Keep the whole face in view.',
      invalid_landmarks: 'The detected facial landmarks are inconsistent. Choose a clear photo with the whole face visible.',
      face_not_frontal: 'The face is too far turned. Look more directly toward the camera.',
      processing_limit: 'This face exceeded the comparison limit for that frame. Choose another capture or increase Faces compared per analysis frame.',
      alignment_failed: 'The face could not be aligned for comparison. Choose a clear, more frontal capture.',
      recognition_disabled: 'Identity comparison was unavailable when this face was captured.',
      not_evaluated: 'Identity features were not calculated for this capture. Choose a newer evaluated capture.',
    };
    const reasons = qualityReasons(capture).map((reason) => descriptions[reason] || reason.replaceAll('_', ' '));
    return reasons.length ? reasons : eligible(capture) ? [] : ['This capture has no usable face reference. Choose a clearer, evaluated capture.'];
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
    document.dispatchEvent(new CustomEvent('facelab:view', {detail: state.view}));
    syncPreview();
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
      for (const id of ['acceleration-badge', 'live-acceleration-badge']) {
        $(id).textContent = 'Status unavailable'; $(id).className = 'acceleration-badge muted';
      }
      $('metric-fps').textContent = '—';
      $('metric-inference').textContent = localText('Analysis unavailable', 'ניתוח לא זמין');
      $('face-overlays').replaceChildren();
      $('live-face-list').replaceChildren(node('span', 'muted small', 'Analysis is unavailable. Camera video has its own connection.'));
      $('frame-timestamp').textContent = 'Analysis unavailable';
      if (isAnalysisView()) {
        cancelAnalysisFrame(); $('live-image').hidden = true; $('video-empty').hidden = false;
        $('stream-status').textContent = 'ANALYSIS OFFLINE';
        $('stream-status').className = 'tiny-badge offline';
        $('video-empty-title').textContent = 'Analysis unavailable';
        $('video-empty-description').textContent = 'Analyzed frames will resume when the application connection returns.';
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
      if (!snapshot.status.running && !snapshot.status.error && !['loading', 'warming', 'failed'].includes(snapshot.status.acceleration?.state)) notices.push('The analysis engine has not produced a recent frame. Check the application log if this continues.');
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
    const acceleration = renderAcceleration(status.acceleration, camera.backend);
    $('version-label').textContent = 'Face Recognition Lab ' + (snapshot.version || '');
    $('device-name').textContent = camera.model || 'AXIS camera';
    $('device-detail').textContent = [acceleration.detector + ' detection', camera.width && camera.height ? camera.width + ' × ' + camera.height : ''].filter(Boolean).join(' · ');
    $('last-update').textContent = 'Updated ' + time(new Date().toISOString());
    $('metric-faces').textContent = integer(snapshot.faces.length);
    $('metric-known').textContent = integer(snapshot.faces.filter((face) => face.state === 'recognized').length);
    $('metric-unknown').textContent = integer(snapshot.faces.filter((face) => face.state !== 'recognized').length);
    $('metric-frame-detail').textContent = camera.width && camera.height ? camera.width + ' × ' + camera.height + ' analysis' : 'Latest analyzed frame';
    const analyzing = status.running && !status.performance?.motion_paused && !(status.frame_age_seconds >= 5);
    $('metric-fps').textContent = analyzing && number(status.fps) !== null ? status.fps.toFixed(1) : '—';
    $('metric-inference').textContent = !analyzing ? localText('Analysis paused', 'הניתוח מושהה') : number(status.inference_ms) === null ? 'Measured on the device' : Math.round(status.inference_ms) + ' ms latest analysis';
    const performance = number(status.performance?.total_ms) !== null && status.performance.total_ms > 0 ? status.performance : {};
    const performanceDetails = [];
    if (number(performance.requested_fps) !== null) performanceDetails.push(localText('Analysis ceiling ', 'תקרת ניתוח ') + performance.requested_fps + ' FPS');
    if (number(performance.target_fps) !== null) performanceDetails.push(localText('Target ', 'יעד ') + performance.target_fps + ' FPS');
    if (number(performance.total_ms) !== null && number(status.fps) !== null) performanceDetails.push(status.fps.toFixed(1) + ' FPS measured');
    if (number(performance.cpu_threads) !== null) performanceDetails.push('CPU thread limit ' + performance.cpu_threads);
    if (number(performance.detector_width) !== null) performanceDetails.push('detector ' + performance.detector_width + ' px');
    for (const [key, label] of [['detector_ms', 'detection'], ['recognition_ms', 'quality + identity'], ['preview_ms', 'analysis preview'], ['total_ms', 'total']]) {
      if (key === 'preview_ms' && performance.preview_encoded === false) { performanceDetails.push(localText('Preview encoding idle', 'קידוד התצוגה בהמתנה')); continue; }
      if (number(performance[key]) !== null) performanceDetails.push(Math.round(performance[key]) + ' ms ' + label);
    }
    if (number(performance.skipped_capture_frames) !== null) performanceDetails.push(integer(performance.skipped_capture_frames) + ' queued capture frames skipped');
    $('performance-summary').textContent = performanceDetails.length ? performanceDetails.join(' · ') : 'Waiting for processing measurements.';
    if (number(camera.cpu_threads_available) !== null) $('setting-cpu_threads').title = camera.cpu_threads_available + ' CPU threads available; the camera caps the active count automatically.';
    $('nav-capture-count').textContent = integer(status.captures_count ?? snapshot.captures.length);
    $('nav-people-count').textContent = integer(snapshot.people.length);
    if (changed('captures', snapshot.captures)) {
      if (!state.historyPage) renderCaptures();
      renderRecent(); renderEvents();
    }
    if (changed('people', [snapshot.people, snapshot.groups || []])) {
      renderGroupFilter(); renderPeople();
      if ($('groups-dialog').open && !state.groupsWorking) renderGroups();
      if ($('person-dialog').open && !state.profileWorking) renderProfile(false);
    }
    onlineButton($('manage-groups'));
    if (changed('events', snapshot.events)) renderEvents();
    if (changed('integrations', [snapshot.integrations, snapshot.settings.axis_events_enabled, snapshot.settings.webhook_enabled])) renderIntegrations();
    if (!state.settingsDirty && changed('settings', snapshot.settings)) fillSettings(snapshot.settings);
    const total = status.captures_count ?? snapshot.captures.length;
    $('capture-storage').textContent = integer(total) + ' captures · ' + bytes(status.storage_bytes) + ' / ' + bytes(status.storage_limit_bytes) + ' · up to ' + snapshot.settings.retention_days + ' days';
    const policy = status.capture_policy;
    $('capture-policy-summary').hidden = !policy;
    if (policy) $('capture-policy-summary').textContent = 'Since app start · ' + integer(policy.saved) +
      ' saved · ' + integer(policy.quality_rejected) + ' quality rejections' +
      (Number.isFinite(policy.focus_rejected) ? ' · ' + integer(policy.focus_rejected) + ' low focus' : '') +
      ' · ' + integer(policy.duplicates_suppressed) + ' repeats suppressed. Earlier history is retained.';
    onlineButton($('clear-captures'), !total);
    onlineButton($('clear-events'), !snapshot.events.length);
    onlineButton($('export-events'), !snapshot.events.length);
    onlineButton($('export-gallery'), !snapshot.people.length);
    onlineButton($('import-gallery'));
    updateSelection();
    if (isAnalysisView()) requestFrame(snapshot);
    else {
      const fresh = status.running && (number(status.frame_age_seconds) === null || status.frame_age_seconds < 5);
      if (fresh) renderOverlays(snapshot.faces, false);
      else { $('face-overlays').replaceChildren(); $('live-face-list').replaceChildren(node('span', 'muted small', previewText('Waiting for recent analysis results.', 'ממתין לתוצאות הניתוח.'))); }
      $('frame-timestamp').textContent = (fresh ? previewText('Latest analysis ', 'ניתוח עדכני ') : previewText('Last analysis ', 'ניתוח אחרון ')) + time(status.frame_at);
    }
    syncButtons();
    document.dispatchEvent(new CustomEvent('facelab:snapshot', {detail: snapshot}));
  }

  // BEGIN ANALYSIS PREVIEW
  function wantsAnalysisPreview() {
    return isAnalysisView() && state.connected && !document.hidden && state.view === 'live' &&
      !$('pause-preview').checked && !document.documentElement.classList.contains('private-mode');
  }

  // An idle camera has no synchronized JPEG yet. Asking for the latest
  // sequence starts its encoder. Never attach live labels to an older JPEG.
  function previewRequest(snapshot) {
    const {status} = snapshot;
    if (!status.running || status.frame_age_seconds >= 5 || !Number.isSafeInteger(status.frame_seq) || status.frame_seq < 1) return null;
    const preview = Object.hasOwn(status, 'preview') ? status.preview : {...status, faces:snapshot.faces};
    const age = preview?.frame_age_seconds ?? status.frame_age_seconds;
    const valid = Number.isSafeInteger(preview?.frame_seq) && preview.frame_seq > 0 && preview.frame_seq <= status.frame_seq &&
      Number.isFinite(age) && age >= 0 && age < 5 && Array.isArray(preview.faces);
    const received = state.lastReceived || Date.now();
    const expires = valid ? received + (5 - age) * 1000 : 0;
    return expires > Date.now() ? {seq:preview.frame_seq, frame:preview, expires} :
      {seq:status.frame_seq, frame:null, expires:0};
  }

  function requestFrame(snapshot) {
    if (!wantsAnalysisPreview()) return;
    const request = previewRequest(snapshot);
    if (!request || (state.frameUrl && (!request.frame || state.frameExpires <= Date.now()))) {
      cancelAnalysisFrame();
      $('live-face-list').replaceChildren();
      $('frame-timestamp').textContent = '—';
      $('stream-status').textContent = previewText('WAITING FOR ANALYSIS', 'ממתין לניתוח');
      $('stream-status').className = 'tiny-badge';
      $('live-image').hidden = true;
      $('video-empty').hidden = false;
      $('video-empty-title').textContent = previewText('Waiting for an analyzed frame', 'ממתין לתמונה מנותחת');
      $('video-empty-description').textContent = previewText('The preview resumes automatically.', 'התצוגה תתחדש אוטומטית.');
    }
    if (!request) return;
    // Each request renews the short lease, even after an encoder stall.
    state.requestedFrame = request;
    if (!state.frameLoading) loadFrame();
  }

  async function loadFrame() {
    const request = state.requestedFrame;
    state.requestedFrame = null;
    if (!request || !wantsAnalysisPreview()) return;
    state.frameLoading = true;
    const generation = state.frameGeneration;
    const controller = new AbortController();
    state.frameController = controller;
    const timeout = setTimeout(() => controller.abort(), 4000);
    let objectUrl;
    try {
      const response = await fetch(apiUrl('frame', {seq: request.seq}), {credentials: 'same-origin', cache: 'no-store', signal: controller.signal});
      if (generation !== state.frameGeneration || !wantsAnalysisPreview()) return;
      if (response.status === 404 || response.status === 204 || response.status === 202) {
        if (!state.frameWarmup && !state.frameUrl) {
          state.frameWarmup = true;
          schedulePoll(250);
        }
        return;
      }
      if (!response.ok) throw new Error('Frame HTTP ' + response.status);
      if (!request.frame || request.seq === state.displayedSeq || request.expires <= Date.now()) return;
      objectUrl = URL.createObjectURL(await response.blob());
      const decoded = new Image();
      decoded.src = objectUrl;
      await decoded.decode();
      if (generation !== state.frameGeneration || !wantsAnalysisPreview() || request.expires <= Date.now()) return;
      const previous = state.frameUrl;
      state.frameUrl = objectUrl;
      objectUrl = null;
      $('live-image').src = state.frameUrl;
      $('live-image').hidden = false;
      $('video-empty').hidden = true;
      if (decoded.naturalWidth && decoded.naturalHeight) $('video-stage').style.aspectRatio = decoded.naturalWidth + ' / ' + decoded.naturalHeight;
      $('preview-detail').textContent = previewText('Analyzed frame · ', 'תמונה מנותחת · ') + previewSize(decoded.naturalWidth + 'x' + decoded.naturalHeight) + previewText(' preview · synchronized results', ' בתצוגה · תוצאות מסונכרנות');
      state.displayedSeq = request.seq;
      state.frameExpires = request.expires; state.frameWarmup = false;
      renderOverlays(request.frame.faces);
      $('frame-timestamp').textContent = previewText('Frame ', 'תמונה ') + time(request.frame.frame_at);
      $('stream-status').textContent = previewText('LIVE', 'שידור חי');
      $('stream-status').className = 'tiny-badge live';
      if (previous) URL.revokeObjectURL(previous);
    } catch (_) {
      if (generation === state.frameGeneration && wantsAnalysisPreview()) {
        $('stream-status').textContent = previewText('RETRYING', 'מנסה שוב');
        $('stream-status').className = 'tiny-badge offline';
        if (!state.frameUrl) {
          $('video-empty-title').textContent = previewText('Waiting for a camera frame', 'ממתין לתמונה מהמצלמה');
          $('video-empty-description').textContent = previewText('The application is reachable. The preview will retry automatically.', 'היישום מחובר. השידור יתחדש אוטומטית.');
        }
      }
    } finally {
      clearTimeout(timeout);
      if (objectUrl) URL.revokeObjectURL(objectUrl);
      if (state.frameController === controller) state.frameController = null;
      state.frameLoading = false;
      if (state.requestedFrame) loadFrame();
    }
  }
  // END ANALYSIS PREVIEW

  function focusText(quality) {
    return Number.isFinite(quality?.focus) && quality.focus >= 0 && quality.focus <= 100 ?
      localText('Focus ', 'מיקוד ') + Math.round(quality.focus) + '/100' : '';
  }

  function renderOverlays(faces, withBoxes = true) {
    const fragment = document.createDocumentFragment();
    const labels = document.createDocumentFragment();
    for (const face of faces) {
      const box = face.bbox || {};
      if (withBoxes && [box.x, box.y, box.w, box.h].every((value) => number(value) !== null)) {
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
      const metrics = [previewText('Detection ', 'איתור ') + score(face.detection_score), previewText('Similarity ', 'דמיון ') + score(face.similarity)];
      if (number(face.quality?.score) !== null) metrics.push(previewText('Quality ', 'איכות ') + integer(face.quality.score) + '/100');
      if (focusText(face.quality)) metrics.push(focusText(face.quality));
      if (face.quality?.capture_reasons?.includes('low_focus')) metrics.push(localText('Skipped for blur', 'דילוג עקב טשטוש'));
      if (face.state === 'pending' && face.required_frames) metrics.push(previewText('Confirmation ', 'אימות ') + integer(face.confirmation_frames) + '/' + integer(face.required_frames));
      if (face.zone) metrics.push(previewText('Zone ', 'אזור ') + face.zone);
      label.append(node('span', 'legend-dot ' + faceClass(face)), node('strong', '', faceLabel(face)), node('span', 'muted', metrics.join(' · ')));
      const reasons = qualityReasons(face);
      if (reasons.length) label.append(node('span', 'quality-reasons', reasons.join(', ').replaceAll('_', ' ')));
      labels.append(label);
    }
    $('face-overlays').replaceChildren(fragment);
    if (!faces.length) labels.append(node('span', 'muted small', previewText('No face in this analyzed frame.', 'לא אותרו פנים בתמונה המנותחת.')));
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
      detail.append(node('strong', '', faceLabel(capture)), node('span', '', [localText('Similarity ', 'דמיון ') + score(capture.similarity), focusText(capture.quality)].filter(Boolean).join(' · ')), node('small', '', time(capture.timestamp)));
      button.append(detail, icon('arrow'));
      button.addEventListener('click', () => openEnrollment([capture.id]));
      fragment.append(button);
    }
    replaceList($('recent-captures'), fragment);
  }

  function renderCaptures() {
    const t = state.gallery?.t ?? ((en) => en);
    const all = state.historyPage ?? state.snapshot?.captures ?? [];
    const captures = all.filter((capture) => state.captureFilter === 'all' || (state.captureFilter === 'known' ? capture.state === 'recognized' : capture.state !== 'recognized'));
    if (!captures.length) {
      emptyState($('capture-grid'), 'captures', state.historyPage || all.length ? t('No captures match this filter', 'אין התאמות לחיפוש') : t('Your capture gallery is empty', 'אין תמונות שמורות'), state.historyPage || all.length ? t('Try clearing some filters or change the date range.', 'נסו לשנות את המסננים או את טווח התאריכים.') : t('Captures appear after a face passes the configured checks.', 'תמונות יוצגו לאחר שיעברו את בדיקות האיכות.'));
      return;
    }
    const fragment = document.createDocumentFragment();
    for (const capture of captures) {
      const card = node('article', 'capture-card');
      card.classList.toggle('selected', state.selected.has(String(capture.id)));
      const thumb = node('div', 'thumb-wrap');
      thumb.append(image('capture', capture.id, 'Face captured ' + time(capture.timestamp, true)), node('span', 'capture-badge ' + faceClass(capture), capture.state === 'unknown' ? t('Unknown', 'לא מוכר') : faceLabel(capture)));
      const selection = node('label', 'capture-select');
      const checkbox = node('input'); checkbox.type = 'checkbox'; checkbox.checked = state.selected.has(String(capture.id)); checkbox.disabled = !eligible(capture);
      checkbox.dataset.focusKey = 'select-' + capture.id;
      checkbox.setAttribute('aria-label', 'Select capture from ' + time(capture.timestamp, true));
      checkbox.addEventListener('change', () => {
        if (checkbox.checked && state.selected.size >= 20) { checkbox.checked = false; toast('Select up to 20 references for one person.', 'error'); return; }
        if (checkbox.checked) state.selected.add(String(capture.id)); else state.selected.delete(String(capture.id));
        state.gallery?.select(capture, checkbox.checked);
        card.classList.toggle('selected', checkbox.checked); updateSelection();
      });
      selection.append(checkbox); thumb.append(selection);
      const body = node('div', 'capture-card-body');
      body.append(node('div', 'capture-card-title', time(capture.timestamp, true)));
      const scores = node('div', 'score-pair');
      for (const [label, value] of [[t('Detection', 'איתור'), capture.detection_score], [t('Similarity', 'דמיון'), capture.similarity]]) {
        const part = node('div'); part.append(node('span', '', label), node('strong', '', score(value))); scores.append(part);
      }
      body.append(scores);
      const quality = capture.quality || {};
      const details = node('p', 'capture-quality');
      if (!eligible(capture)) details.textContent = enrollmentReasons(capture).join(' ');
      else {
        const focus = focusText(quality);
        const dims = quality.crop_width > 0 && quality.crop_height > 0 ?
          previewSize(quality.crop_width + 'x' + quality.crop_height) + ' px' :
          number(quality.face_width) !== null ? Math.round(quality.face_width) + t(' px face', ' פיקסלים') : '';
        if (focus) details.append(node('span', 'capture-focus', focus), node('br'));
        if (dims) details.append(node('span', '', dims));
        if (number(quality.blur) !== null) details.append(node('span', '', (dims ? ' · ' : '') + t('Sharpness ', 'חדות ') + Math.round(quality.blur)));
      }
      body.append(details);
      const actions = node('div', 'capture-actions');
      const register = onlineButton(node('button', 'button secondary', t('Register face', 'רישום פנים')), !eligible(capture)); register.type = 'button';
      register.dataset.focusKey = 'register-' + capture.id;
      register.setAttribute('aria-label', 'Register face captured ' + time(capture.timestamp, true));
      register.addEventListener('click', () => openEnrollment([capture.id]));
      const remove = onlineButton(node('button', 'icon-button')); remove.type = 'button'; remove.setAttribute('aria-label', 'Delete capture from ' + time(capture.timestamp, true)); remove.append(icon('trash'));
      remove.dataset.focusKey = 'delete-' + capture.id;
      remove.addEventListener('click', () => confirm('Delete capture?', 'This removes this captured image from history. Saved person references remain available.', 'Delete capture', async () => {
        await api('capture_delete', {id: capture.id}); state.selected.delete(String(capture.id)); state.gallery?.refresh(); requestRefresh(); toast('Capture deleted.');
      }));
      state.gallery?.decorateCapture(body, capture, thumb);
      actions.append(register, remove); body.append(actions); card.append(thumb, body); fragment.append(card);
    }
    replaceList($('capture-grid'), fragment);
  }

  function updateSelection() {
    $('capture-selection').hidden = !state.selected.size;
    $('selection-count').textContent = document.documentElement.lang === 'he' ? 'נבחרו ' + state.selected.size + ' תמונות' : state.selected.size + ' capture' + (state.selected.size === 1 ? '' : 's') + ' selected';
    onlineButton($('register-selected'), !state.selected.size);
    state.gallery?.pruneSelection();
  }

  function renderPeople() {
    const t = state.gallery?.t ?? ((en) => en);
    const people = state.snapshot?.people || [];
    const query = $('people-search').value.trim().toLocaleLowerCase();
    const results = filterPeople(people, query, $('people-group-filter').value);
    const shown = state.gallery?.peoplePage(results) ?? results;
    $('people-summary').textContent = integer(people.length) + t(' people · ', ' אנשים · ') + integer(people.reduce((total, person) => total + (Number(person.templates) || 0), 0)) + t(' references', ' תמונות ייחוס');
    if (!shown.length) { emptyState($('people-grid'), 'people', people.length ? 'No matching people' : 'No one registered yet', people.length ? 'Try another name or group.' : 'Register a clear face from Face captures to create your first person.'); return; }
    const fragment = document.createDocumentFragment();
    for (const person of shown) {
      const card = node('article', 'person-card');
      const heading = node('div', 'person-card-top');
      const avatar = node('div', 'person-avatar', String(person.name || '?').split(/\s+/).slice(0, 2).map((part) => part[0]).join('').toLocaleUpperCase());
      const primary = primaryReference(person);
      if (primary || person.portrait_url) { const portrait = image(primary ? 'reference' : 'portrait', primary ? primary.id : person.id, 'Reference portrait for ' + person.name); portrait.addEventListener('error', () => portrait.remove(), {once: true}); avatar.append(portrait); }
      const title = node('div'); title.append(node('h3', '', person.name || 'Unnamed person'), node('p', 'muted', integer(person.templates) + t(' saved reference' + (person.templates === 1 ? '' : 's'), ' תמונות ייחוס')));
      heading.append(avatar, title);
      const footer = node('div', 'person-card-bottom');
      footer.append(node('span', 'muted small', person.created_at ? t('Added ', 'נוסף בתאריך ') + time(person.created_at, true) : t('Stored on this camera', 'שמור במצלמה זו')));
      const manage = onlineButton(node('button', 'button secondary', t('Manage', 'ניהול'))); manage.type = 'button'; manage.setAttribute('aria-label', 'Manage ' + person.name); manage.addEventListener('click', () => openPerson(person.id)); footer.append(manage);
      manage.dataset.focusKey = 'manage-' + person.id;
      card.append(heading);
      const labels = node('div', 'person-group-tags');
      const groups = (state.snapshot.groups || []).filter((group) => (person.group_ids || []).includes(group.id));
      if (groups.length) for (const group of groups) {
        const tag = node('span', 'group-tag', group.name);
        if (/^#[a-f0-9]{6}$/i.test(group.color)) tag.style.borderInlineStart = '4px solid ' + group.color;
        labels.append(tag);
      }
      else labels.append(node('span', 'ungrouped-label', t('Ungrouped', 'ללא קבוצה')));
      state.gallery?.decoratePerson(heading, person);
      card.append(labels, footer); fragment.append(card);
    }
    replaceList($('people-grid'), fragment);
  }

  function renderEvents() {
    const events = state.snapshot.events;
    $('event-count').textContent = localText('Newest ' + events.length + ' events · times shown in your browser’s time zone', events.length + ' אירועים אחרונים · השעה מוצגת לפי אזור הזמן של הדפדפן');
    const eventLabels = new Map([
      ['recognized', localText('Known person', 'אדם מוכר')], ['unknown', localText('Unknown face', 'פנים לא מוכרות')],
      ['count', localText('Face count', 'מספר פנים')], ['test', localText('Integration test', 'בדיקת חיבור')],
      ['fault', localText('Analysis stopped', 'הניתוח הופסק')], ['recovered', localText('Analysis resumed', 'הניתוח התחדש')],
    ]);
    const fragment = document.createDocumentFragment();
    for (const event of events) {
      const row = node('tr');
      const at = node('td', 'event-time', time(event.timestamp, true)); at.title = event.timestamp || '';
      const type = node('td'); type.append(node('span', 'event-type ' + (event.type === 'recognized' ? 'known' : event.type === 'unknown' ? 'unknown' : ''), eventLabels.get(event.type) || event.type));
      const person = node('td', '', event.type === 'count' ? integer(event.face_count) :
        event.person_name || (event.type === 'unknown' ? localText('Unknown', 'לא מוכר') : '—'));
      if (event.zone_id) person.append(node('div', 'muted small', event.zone_id));
      const identity = ['recognized', 'unknown'].includes(event.type);
      const similarity = node('td', '', identity ? score(event.similarity) : '—');
      if (identity && number(event.quality) !== null) similarity.append(node('div', 'muted small', localText('Quality ', 'איכות ') + integer(event.quality) + '/100'));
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

  // BEGIN SETTINGS CONTROLS
  function buildSettings() {
    for (const [container, key, labelText, type, min, max, step, help] of fieldDefinitions) {
      const title = advancedHelp[key] ? localText(labelText, advancedHelp[key][0]) : labelText;
      const description = advancedHelp[key] ? localText(help, advancedHelp[key][1]) : help;
      const label = node('label', type === 'checkbox' ? 'checkbox-field' : 'field');
      const input = node(type === 'select' ? 'select' : 'input'); input.id = 'setting-' + key; input.name = key; if (type !== 'select') input.type = type; input.disabled = true;
      input.dataset.setting = key;
      if (type === 'number') { input.min = min; input.max = max; input.step = step; input.required = true; }
      if (advancedChoices[key]) for (const [value, text] of advancedChoices[key]) {
        const option = node('option', '', text); option.value = value; input.append(option);
      }
      if (key === 'detector_width') for (const size of [320, 480, 640]) { const option = node('option', '', size + ' px'); option.value = String(size); input.append(option); }
      if (key === 'detector_backend') for (const [value, text] of detectorChoices) { const option = node('option', '', text); option.value = value; input.append(option); }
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
      if (type === 'checkbox') input.checked = !!settings[key]; else input.value = settings[key] ?? (key === 'detector_backend' ? 'cpu' : '');
      input.disabled = settings[key] === undefined;
    }
    $('setting-webhook_token').value = ''; $('setting-webhook_token').disabled = false;
    $('clear-webhook-token').checked = false; $('clear-webhook-token').disabled = false;
    $('token-status').textContent = settings.webhook_token_set ? 'A token is saved on the camera. It is never returned to this page. Enter a new value to replace it.' : 'No token is saved. Enter one only if your receiving endpoint requires it.';
    state.settingsDirty = false; $('unsaved-indicator').hidden = true; setError('settings-error', ''); syncButtons();
    updateBackendHint();
  }

  function markSettingsDirty() {
    state.settingsDirty = true; $('unsaved-indicator').hidden = false; syncButtons();
    updateBackendHint();
  }

  async function saveSettings(event) {
    event.preventDefault();
    if (!$('settings-form').reportValidity()) return;
    // busy() locks the form, so capture which fields the camera supports first.
    const enabled = fieldDefinitions.filter(([, key]) => !$('setting-' + key).disabled);
    await busy($('save-settings'), async () => {
      const payload = {};
      for (const [, key, , type] of enabled) {
        const input = $('setting-' + key);
        const value = readSettingValue(key, type, input);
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
  // END SETTINGS CONTROLS

  function openEnrollment(ids) {
    if (ids.length > 20) { toast('Select up to 20 reference captures for one person.', 'error'); return; }
    const captures = ids.map((id) => state.gallery?.findCapture(id) ??
      state.snapshot.captures.find((item) => String(item.id) === String(id))).filter(Boolean);
    if (captures.length !== ids.length) { toast('One of these captures is no longer in the recent list. Select a current capture.', 'error'); requestRefresh(); return; }
    state.enrollIds = captures.map((capture) => capture.id);
    state.gallery?.enrollmentPreview(captures);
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
    $('enroll-quality').textContent = unsuitable.length ? 'Cannot save this selection as a reference. ' + [...new Set(unsuitable.flatMap(enrollmentReasons))].join(' ') + ' Older quality-check captures may still be in history; they cannot be used for enrollment.' : '';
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
    if (!state.connected || !state.enrollIds.length || state.enrollIds.some((id) => !eligible(state.gallery?.findCapture(id) ?? state.snapshot?.captures.find((capture) => capture.id === id) ?? {}))) {
      setError('enroll-error', 'Select a current capture that passes the enrollment quality checks.'); return;
    }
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
      await (state.gallery?.checkedWrite ?? api)('enroll', payload);
      $('enroll-dialog').close(); state.selected.clear(); renderCaptures(); updateSelection();
      toast('Reference saved for ' + payload.name + '. The camera will compare new observations with the updated gallery.'); requestRefresh();
    }, 'enroll-error');
  }

  // BEGIN PEOPLE HELPERS
  function filterPeople(people, query, groupId) {
    const search = String(query || '').trim().toLocaleLowerCase();
    return people.filter((person) => [person.name, person.notes].some((field) => String(field || '').toLocaleLowerCase().includes(search)) &&
      (!groupId || (groupId === 'ungrouped' ? !(person.group_ids || []).length : (person.group_ids || []).includes(groupId))));
  }

  function primaryReference(person) {
    return (person.references || []).find((reference) => reference.primary && reference.has_image) ||
      (person.references || []).find((reference) => reference.has_image) || null;
  }

  function profilePayload(id, name, groupIds, availableGroups) {
    const displayName = String(name || '').trim();
    if (!displayName) throw new Error('Enter the person’s name.');
    if (displayName.length > 96 || /[\x00-\x1f\x7f]/.test(displayName)) throw new Error('Use a display name of 1 to 96 characters without control characters.');
    const existing = new Set(availableGroups.map((group) => group.id));
    const selected = [...new Set(groupIds)];
    if (selected.some((group) => !existing.has(group))) throw new Error('A selected group no longer exists. Review the person’s groups and try again.');
    return {id, name: displayName, group_ids: selected};
  }

  async function prepareReferencePhoto(file) {
    const supportedMime = /^image\/(jpeg|png|webp)$/i.test(file?.type || '');
    const supportedName = /\.(jpe?g|png|webp)$/i.test(file?.name || '');
    if (!file || (!supportedMime && (file.type || !supportedName))) throw new Error('Choose a JPEG, PNG, or WebP photo.');
    if (!Number.isFinite(file.size) || file.size <= 0 || file.size > 12 * 1024 * 1024) throw new Error('Choose a photo smaller than 12 MiB.');
    let bitmap;
    try { bitmap = await createImageBitmap(file, {imageOrientation: 'from-image'}); }
    catch (_) { throw new Error('This photo could not be opened. Save it as a JPEG or PNG and try again.'); }
    try {
      if (!Number.isFinite(bitmap.width) || !Number.isFinite(bitmap.height) || bitmap.width < 64 || bitmap.height < 64 || bitmap.width * bitmap.height > 40000000) {
        throw new Error('Choose a photo at least 64 × 64 pixels and no larger than 40 megapixels.');
      }
      const scale = Math.min(1, 1600 / Math.max(bitmap.width, bitmap.height));
      const canvas = document.createElement('canvas');
      canvas.width = Math.max(1, Math.round(bitmap.width * scale));
      canvas.height = Math.max(1, Math.round(bitmap.height * scale));
      const context = canvas.getContext('2d');
      if (!context) throw new Error('This browser cannot prepare the photo. Try an up-to-date browser.');
      context.fillStyle = '#ffffff'; context.fillRect(0, 0, canvas.width, canvas.height);
      context.drawImage(bitmap, 0, 0, canvas.width, canvas.height);
      const encode = (quality) => new Promise((resolve) => canvas.toBlob(resolve, 'image/jpeg', quality));
      let blob = await encode(0.92);
      if (blob && blob.size > 2 * 1024 * 1024) blob = await encode(0.82);
      if (!blob || blob.type !== 'image/jpeg' || !blob.size || blob.size > 2 * 1024 * 1024) throw new Error('This photo is too large to upload. Choose a smaller photo.');
      const bytes = new Uint8Array(await blob.arrayBuffer());
      let binary = '';
      for (let offset = 0; offset < bytes.length; offset += 8192) binary += String.fromCharCode(...bytes.subarray(offset, offset + 8192));
      return {blob, image_base64: btoa(binary), width: canvas.width, height: canvas.height};
    } finally { bitmap.close(); }
  }
  // END PEOPLE HELPERS

  // BEGIN PEOPLE CONTROLS
  function renderGroupFilter() {
    const filter = $('people-group-filter'); const previous = filter.value;
    const options = [['', 'All groups'], ['ungrouped', 'Ungrouped'], ...(state.snapshot?.groups || []).map((group) => [group.id, group.name])];
    filter.replaceChildren(...options.map(([id, name]) => { const option = node('option', '', name); option.value = id; return option; }));
    filter.value = options.some(([id]) => id === previous) ? previous : '';
  }

  function currentPerson() { return state.snapshot?.people.find((item) => item.id === state.personId); }

  function applyPeopleMutation(result) {
    if (!state.snapshot) return;
    if (Array.isArray(result.people)) state.snapshot.people = result.people;
    if (Array.isArray(result.groups)) state.snapshot.groups = result.groups;
    delete state.renderKeys.people;
    renderGroupFilter(); renderPeople();
    if ($('groups-dialog').open) renderGroups();
    if ($('person-dialog').open) renderProfile(false);
    requestRefresh();
  }

  function clearPhotoSelection() {
    state.photoGeneration += 1;
    if (state.photoUpload?.url) URL.revokeObjectURL(state.photoUpload.url);
    state.photoUpload = null;
    $('photo-upload-preview').removeAttribute('src'); $('photo-upload-preview').hidden = true;
    $('photo-upload-panel').hidden = true; $('person-photo-file').value = '';
    onlineButton($('person-upload-photo'), true);
  }

  function syncProfileControls() {
    const person = currentPerson();
    const unavailable = state.profileWorking || !person;
    $('person-dialog').setAttribute('aria-busy', String(state.profileWorking));
    $('person-dialog').querySelectorAll('button').forEach((button) => {
      if (button.hasAttribute('data-close-dialog') || button.id === 'person-cancel-photo') button.disabled = state.profileWorking;
      else onlineButton(button, unavailable || button.dataset.profileUnavailable === 'true');
    });
    $('person-dialog').querySelectorAll('input').forEach((input) => { input.disabled = unavailable || !state.connected; });
    onlineButton($('person-add-photo'), unavailable || Number(person?.templates) >= 20);
    onlineButton($('person-upload-photo'), unavailable || !state.photoUpload || Number(person?.templates) >= 20);
  }

  function renderProfile(resetFields) {
    const person = currentPerson();
    if (!person) { setError('person-error', 'This person is no longer registered. Close this profile and refresh the people list.'); syncProfileControls(); return; }
    const selected = resetFields ? new Set(person.group_ids || []) : new Set([...$('person-groups').querySelectorAll('input:checked')].map((input) => input.value));
    if (resetFields) { $('person-name').value = person.name; state.gallery?.fillProfile(person); state.profileDirty = false; }
    $('person-title').textContent = person.name;
    $('person-detail').textContent = integer(person.templates) + ' of 20 reference slots used. Add a photo or select another face capture to improve this person’s references.';
    const primary = primaryReference(person);
    $('person-portrait').replaceChildren();
    if (primary || person.portrait_url) $('person-portrait').append(image(primary ? 'reference' : 'portrait', primary ? primary.id : person.id, 'Profile photo for ' + person.name));
    else $('person-portrait').append(icon('face'), node('span', '', 'No profile photo'), node('small', '', 'Add a photo below'));
    const groups = state.snapshot.groups || [];
    const choices = groups.map((group) => {
      const label = node('label', 'group-choice'); const input = node('input');
      input.type = 'checkbox'; input.value = group.id; input.checked = selected.has(group.id);
      input.addEventListener('change', () => { state.profileDirty = true; });
      label.append(input, node('span', '', group.name)); return label;
    });
    $('person-groups').replaceChildren(...(choices.length ? choices : [node('span', 'muted small', 'No groups yet. Create one to organize people.')]));
    const refs = person.references || [];
    const fragment = document.createDocumentFragment();
    for (const reference of refs) {
      const card = node('article', 'reference-card');
      const photo = node('div', 'reference-photo');
      if (reference.has_image) photo.append(image('reference', reference.id, 'Saved reference for ' + person.name));
      else photo.append(icon('face'), node('span', '', 'Imported reference'), node('small', '', 'Original photo not stored'));
      const caption = node('div', 'reference-caption');
      caption.append(node('span', reference.primary ? 'reference-primary' : 'muted small', reference.primary ? 'Profile photo' : reference.has_image ? 'Recognition reference' : 'Recognition reference only'));
      const actions = node('div', 'reference-actions');
      if (reference.has_image && !reference.primary) {
        const primaryButton = node('button', 'button secondary', 'Use as profile'); primaryButton.type = 'button';
        primaryButton.setAttribute('aria-label', 'Use this reference as profile photo for ' + person.name);
        primaryButton.addEventListener('click', () => profileWork(primaryButton, async () => {
          applyPeopleMutation(await api('person_reference_primary', {person_id: person.id, reference_id: reference.id})); toast('Profile photo updated.');
        }));
        actions.append(primaryButton);
      }
      const remove = node('button', 'icon-button', ''); remove.type = 'button'; remove.append(icon('trash'));
      remove.title = person.templates <= 1 ? 'Keep at least one recognition reference' : 'Remove this reference';
      remove.setAttribute('aria-label', remove.title); remove.dataset.profileUnavailable = person.templates <= 1 ? 'true' : 'false';
      remove.addEventListener('click', () => confirm('Remove recognition reference?', 'Remove this saved reference from ' + person.name + '? It will no longer be used for face comparison. The person and their other references will remain.', 'Remove reference', async () => {
        const result = await api('person_reference_delete', {person_id: person.id, reference_id: reference.id});
        applyPeopleMutation(result); toast('Reference removed.');
      }));
      actions.append(remove); caption.append(actions); card.append(photo, caption); fragment.append(card);
    }
    if (!refs.length) fragment.append(node('p', 'muted small', 'This person has saved recognition data. Add a photo to show a profile portrait.'));
    $('person-references').replaceChildren(fragment);
    syncProfileControls();
  }

  function openPerson(id) {
    if (!state.snapshot?.people.some((item) => item.id === id)) return;
    clearPhotoSelection(); state.personId = id; state.profileWorking = false; state.profileDirty = false;
    setError('person-error', ''); renderProfile(true); $('person-dialog').showModal();
  }

  async function profileWork(button, work) {
    if (state.profileWorking || !state.connected || !currentPerson()) return;
    state.profileWorking = true; syncProfileControls();
    try { await busy(button, work, 'person-error'); }
    finally { state.profileWorking = false; syncProfileControls(); }
  }

  async function selectPersonPhoto(event) {
    const file = event.target.files[0]; event.target.value = ''; if (!file || !currentPerson()) return;
    clearPhotoSelection(); setError('person-error', '');
    const generation = state.photoGeneration; const personId = state.personId;
    $('photo-upload-panel').hidden = false; $('photo-upload-title').textContent = 'Preparing photo…';
    $('photo-upload-detail').textContent = 'Opening the selected image.';
    try {
      const prepared = await prepareReferencePhoto(file);
      if (generation !== state.photoGeneration || personId !== state.personId || !$('person-dialog').open) return;
      const url = URL.createObjectURL(prepared.blob); state.photoUpload = {...prepared, url};
      $('photo-upload-preview').src = url; $('photo-upload-preview').hidden = false;
      $('photo-upload-title').textContent = 'Ready to add for ' + currentPerson().name;
      $('photo-upload-detail').textContent = prepared.width + ' × ' + prepared.height + ' pixels · The accepted photo becomes the profile photo.';
      syncProfileControls();
    } catch (error) {
      if (generation !== state.photoGeneration) return;
      clearPhotoSelection(); setError('person-error', error.message);
    }
  }

  async function uploadPersonPhoto() {
    if (!state.photoUpload) return;
    const personId = state.personId; const imageBase64 = state.photoUpload.image_base64;
    await profileWork($('person-upload-photo'), async () => {
      $('photo-upload-title').textContent = 'Checking and adding photo…';
      $('photo-upload-detail').textContent = 'The camera is checking face quality and creating the reference. This can take several seconds.';
      try {
        const result = await (state.gallery?.checkedWrite ?? api)('person_upload', {person_id: personId, image_base64: imageBase64});
        clearPhotoSelection(); applyPeopleMutation(result); toast('Reference photo added. Future observations will use this reference.');
      } catch (error) { $('photo-upload-title').textContent = 'Photo was not confirmed'; $('photo-upload-detail').textContent = 'Review the message below before trying again.'; throw error; }
    });
  }

  async function savePerson(event) {
    event.preventDefault(); if (!$('person-form').reportValidity()) return;
    await profileWork($('rename-person'), async () => {
      const payload = profilePayload(state.personId, $('person-name').value,
        [...$('person-groups').querySelectorAll('input:checked')].map((input) => input.value), state.snapshot.groups || []);
      if (state.gallery) Object.assign(payload, state.gallery.profileFields());
      applyPeopleMutation(await api('person_update', payload)); renderProfile(true); toast('Profile saved.');
    });
  }

  function resetGroupEditor() {
    state.groupEditId = null; if (state.gallery) $('group-color').value = '#65b6ec'; $('group-name').value = ''; $('group-name-label').textContent = 'New group name';
    $('group-save').textContent = 'Create group'; $('group-cancel-edit').hidden = true; setError('groups-error', '');
  }

  function syncGroupControls() {
    $('groups-dialog').setAttribute('aria-busy', String(state.groupsWorking));
    $('groups-dialog').querySelectorAll('button').forEach((button) => {
      if (button.hasAttribute('data-close-dialog')) button.disabled = state.groupsWorking;
      else onlineButton(button, state.groupsWorking || (!state.groupEditId && button.id === 'group-save' && (state.snapshot?.groups || []).length >= 50));
    });
    $('group-name').disabled = state.groupsWorking || !state.connected;
    if (state.gallery) $('group-color').disabled = $('group-name').disabled;
  }

  function renderGroups() {
    const groups = state.snapshot?.groups || []; const fragment = document.createDocumentFragment();
    if (!groups.length) fragment.append(node('p', 'muted groups-empty', 'No groups yet. Create your first group above.'));
    for (const group of groups) {
      const row = node('article', 'group-row'); const description = node('div', 'group-row-description');
      if (/^#[a-f0-9]{6}$/i.test(group.color)) row.style.borderInlineStart = '4px solid ' + group.color;
      const members = Number(group.member_count) || 0;
      description.append(node('h3', '', group.name), node('span', 'muted small', integer(members) + ' ' + (members === 1 ? 'person' : 'people')));
      const actions = node('div', 'toolbar-actions');
      const rename = node('button', 'button secondary', 'Rename'); rename.type = 'button'; rename.setAttribute('aria-label', 'Rename group ' + group.name);
      rename.addEventListener('click', () => { state.groupEditId = group.id; if (state.gallery) $('group-color').value = group.color || '#65b6ec'; $('group-name').value = group.name; $('group-name-label').textContent = 'Group name'; $('group-save').textContent = 'Save group'; $('group-cancel-edit').hidden = false; setError('groups-error', ''); syncGroupControls(); $('group-name').focus(); });
      const remove = node('button', 'icon-button'); remove.type = 'button'; remove.append(icon('trash')); remove.setAttribute('aria-label', 'Delete group ' + group.name);
      remove.addEventListener('click', () => confirm('Delete group?', 'Delete the group “' + group.name + '” and remove it from its members? Registered people and all their photos will remain.', 'Delete group', async () => {
        applyPeopleMutation(await api('group_delete', {id: group.id}));
        if (state.groupEditId === group.id) resetGroupEditor(); syncGroupControls(); toast('Group deleted. Registered people are unchanged.');
      }));
      actions.append(rename, remove); row.append(description, actions); fragment.append(row);
    }
    $('groups-list').replaceChildren(fragment); syncGroupControls();
  }

  function openGroups() { resetGroupEditor(); renderGroups(); $('groups-dialog').showModal(); }

  async function saveGroup(event) {
    event.preventDefault(); if (state.groupsWorking || !$('group-form').reportValidity() || !state.connected) return;
    const name = $('group-name').value.trim(); const editId = state.groupEditId;
    state.groupsWorking = true; syncGroupControls();
    try { await busy($('group-save'), async () => {
      if (!name) throw new Error('Enter a group name.');
      const payload = {name}; if (editId) payload.id = editId;
      if (state.gallery) payload.color = $('group-color').value;
      applyPeopleMutation(await api('group_save', payload)); resetGroupEditor(); toast(editId ? 'Group renamed.' : 'Group created. Assign people from their profile.');
    }, 'groups-error'); } finally { state.groupsWorking = false; syncGroupControls(); }
  }
  // END PEOPLE CONTROLS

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
    const fields = ['id', 'timestamp', 'type', 'person_name', 'person_id', 'group_ids', 'zone_id', 'face_count', 'quality', 'detection_score', 'similarity', 'capture_id', 'axis_status', 'webhook_status', 'webhook_http_status'];
    // Defend against spreadsheet formula interpretation in operator-provided names.
    const cell = (value) => { let text = String(value ?? ''); if (/^\s*[=+\-@]|^[\t\r\n]/.test(text)) text = "'" + text; return '"' + text.replaceAll('"', '""') + '"'; };
    const rows = [fields.map(cell).join(','), ...state.snapshot.events.map((event) => {
      const flat = {...event, axis_status: event.delivery?.axis?.status, webhook_status: event.delivery?.webhook?.status, webhook_http_status: event.delivery?.webhook?.http_status};
      return fields.map((field) => cell(flat[field])).join(',');
    })];
    downloadBlob(new Blob(['\ufeff' + rows.join('\r\n')], {type: 'text/csv;charset=utf-8'}), 'face-lab-recent-events-' + new Date().toISOString().slice(0, 10) + '.csv');
  }

  function exportGallery() { state.gallery?.openBackup(); }

  function importGallery(event) {
    const file = event.target.files[0]; event.target.value = '';
    if (file) state.gallery?.openBackup(file);
  }

  function bind() {
    document.querySelector('.skip-link').addEventListener('click', (event) => { event.preventDefault(); $('main').focus(); });
    window.addEventListener('hashchange', navigate);
    $('reconnect-button').addEventListener('click', requestRefresh);
    document.addEventListener('visibilitychange', () => { syncPreview(); if (!document.hidden) requestRefresh(); });
    $('pause-preview').addEventListener('change', () => syncPreview(true));
    $('preview-mode').addEventListener('change', () => syncPreview(true));
    $('preview-resolution').addEventListener('change', () => syncPreview(true));
    $('preview-reconnect').addEventListener('click', () => { $('pause-preview').checked = false; syncPreview(true); requestRefresh(); });
    window.addEventListener('pagehide', () => { cancelAnalysisFrame(); cameraPreview.stop(); });
    window.addEventListener('pageshow', () => syncPreview());
    document.querySelectorAll('[data-capture-filter]').forEach((button) => button.addEventListener('click', () => {
      state.captureFilter = button.dataset.captureFilter;
      document.querySelectorAll('[data-capture-filter]').forEach((item) => { const active = item === button; item.classList.toggle('active', active); item.setAttribute('aria-pressed', String(active)); });
      renderCaptures();
    }));
    $('people-search').addEventListener('input', renderPeople);
    $('people-group-filter').addEventListener('change', renderPeople);
    $('manage-groups').addEventListener('click', openGroups);
    $('profile-manage-groups').addEventListener('click', openGroups);
    $('group-form').addEventListener('submit', saveGroup);
    $('group-cancel-edit').addEventListener('click', () => { resetGroupEditor(); syncGroupControls(); });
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
    $('person-form').addEventListener('submit', savePerson);
    $('person-name').addEventListener('input', () => { state.profileDirty = true; });
    $('person-add-photo').addEventListener('click', () => $('person-photo-file').click());
    $('person-photo-file').addEventListener('change', selectPersonPhoto);
    $('person-upload-photo').addEventListener('click', uploadPersonPhoto);
    $('person-cancel-photo').addEventListener('click', clearPhotoSelection);
    $('person-dialog').addEventListener('cancel', (event) => { if (state.profileWorking) event.preventDefault(); });
    $('groups-dialog').addEventListener('cancel', (event) => { if (state.groupsWorking) event.preventDefault(); });
    $('person-dialog').addEventListener('close', () => { clearPhotoSelection(); state.profileDirty = false; });
    $('delete-person').addEventListener('click', () => {
      const id = state.personId; const person = state.snapshot.people.find((item) => item.id === id);
      confirm('Delete registered person?', 'Delete ' + (person?.name || 'this person') + ' and all of their references? Future observations will no longer match this entry.', 'Delete person', async () => { await api('person_delete', {id}); $('person-dialog').close(); toast('Person and references deleted.'); requestRefresh(); });
    });
    document.querySelectorAll('[data-close-dialog]').forEach((button) => button.addEventListener('click', () => $(button.dataset.closeDialog).close()));
    $('confirm-submit').addEventListener('click', confirmSubmit);
    $('settings-form').addEventListener('submit', saveSettings);
    $('discard-settings').addEventListener('click', () => { if (state.snapshot) fillSettings(state.snapshot.settings); });
    window.addEventListener('beforeunload', (event) => { if (state.settingsDirty || state.profileDirty) { event.preventDefault(); event.returnValue = ''; } });
  }

  buildSettings();
  bind();
  const lab = Object.freeze({
    $, state, api, apiUrl, toast, requestRefresh, navigate, syncPreview, renderCaptures, renderPeople,
    busy, confirm, downloadBlob, onlineButton, updateSelection, applyPeopleMutation,
    prepareReferencePhoto, setError, renderProfile, currentPerson, clearPhotoSelection, profileWork,
    markSettingsDirty, node, icon, bytes, time, score, integer, syncButtons, renderEvents,
  });
  for (const init of [window.initLabDashboard, window.initLabLive, window.initLabGallery, window.initLabRules]) {
    if (typeof init === 'function') init(lab);
  }
  navigate();
  poll();
})();
