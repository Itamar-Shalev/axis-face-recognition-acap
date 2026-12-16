# Changelog

## 0.4.1 · 2026-12-17 · signing candidate

- Skip synchronized JPEG work without viewers, pair encoded frames with their own metadata and update the calibration collector.
- Reduce UHD NV12 conversion on the ARTPEC-9 path, retain original pixels for SFace and crops, and adjust the adaptive rate in shorter windows.
- Add a noise-aware focus cutoff and rank candidates by focus and quality. Defer compression until a candidate improves the selection.
- Fix empty settings submissions and deterministic ordering of simultaneous captures after restart. Add bilingual diagnostics, export fields and regression tests.
- Support the verified signed 0.4.0 archive as a pinned source for local detector reuse.

See [upgrade notes](docs/RELEASE_0.4.1.md) and the [validation record](docs/VALIDATION.md).

## 0.4.0 · 2026-12-16 · [signed prerelease](https://github.com/Itamar-Shalev/axis-face-recognition-acap/releases/tag/v0.4.0)

- Negotiate native video and analytics separately, up to 4K UHD. Crop faces at the source, support selective scanning, apply zones before comparison and report negotiated dimensions.
- Adapt processing to measured cost and drops. Show timing, process memory, CPU and verified detector status. Export a timed diagnostic report.
- Check exposure, contrast, landmarks and image quality, gate close identity decisions and suppress ambiguous events. Add review labels without automatic enrollment.
- Add a bilingual dashboard, searchable capture history, richer profiles, dated activation, duplicate warnings, batch enrollment, encrypted backups and previewed merge or replacement.
- Add scheduled AXIS and webhook rules, count and analysis health events, outbound redaction, bounded retries, HTTPS mirrors and an importable Node-RED example.
- Keep the 0.3 gallery and SFace model, add pinned detector reuse for local builds, and expand browser, runtime, transport policy and packaging tests.

See [upgrade and validation notes](docs/RELEASE_0.4.0.md).

## 0.3.0 — ARTPEC-9 DLPU development

- Add a real YuNet detector backend using Larod `a9-dlpu-tflite`. Keep the pinned
  SFace CPU recognizer and registered gallery compatible. Load one private model
  and reuse bounded, mapped quantized tensors with DMA synchronization.
- Supervise Larod in an isolated worker executable with a five-minute model-load
  deadline and three-second inference deadline. Ordinary worker/service failures
  select explicit CPU fallback in Auto, or pause analysis in DLPU-required mode;
  native video and the application API remain independent.
- Validate candidate SHA-256, preprocessing and port/shape/type contracts;
  quantize BGR inputs with a byte lookup, decode all YuNet heads, and map landmarks
  to the source frame. Report DLPU active only after an actual job and successful
  output decoding, not merely after a resource grant or model load.
- Add English processor controls and status for detector/recognizer backends,
  model preparation, latest DLPU job, calibration and failure reasons.
- Add private scene collection, local conversion/contract export, a strictly
  validated `--dlpu-candidate-dir` build option, and aggregate read-only CPU/DLPU
  measurement. Keep images, galleries and credentials out of the build context.
- Add portable, differential OpenCV, fake-Larod and process-failure regression
  checks. Synthetic model conversion remains diagnostic-only. **Default CI
  packages contain no calibrated DLPU candidate and use CPU fallback.** Actual
  ARTPEC-9 compilation, accuracy and performance are still hardware gates.

## 0.2.4 — clear captures, editable profiles and people groups

- Stop persisting low-quality detections. Require separate capture confidence,
  face size, eye distance and sharpness gates; select a best frame after several
  consecutive qualified observations. Reduce repeats across brief track changes
  using a bounded identity/embedding cache and a configurable duplicate window.
- Add five-landmark consistency and severe-pose checks. Do not JPEG-encode
  rejected crops. Preserve live quality diagnostics and existing history.
- Add photo upload inside Manage person. Validate a bounded JPEG before decoding,
  require exactly one usable face, extract a real SFace reference, and save its
  portrait. Serialize upload inference against live analysis; native video is
  independent. Uploads use the existing authenticated write-session transport.
- Add primary-photo selection, individual reference removal, persistent named
  groups, multiple group memberships and a group filter. Migrate legacy
  photo-less references without losing their embeddings.
- Extend private gallery backups and the Python enrollment tool to preserve
  reference metadata, primary portraits and groups. Reference images remain
  separate from capture FIFO. Add regression coverage for persistence, validation,
  quality filtering, duplicate suppression, UI operations and HTTP body limits.

## 0.2.3 — camera-compatible write sessions

- Fix enrollment and settings writes when the camera's FastCGI handoff omits
  Fetch Metadata or rewrites the external HTTPS scheme/authority. The 0.2.2
  metadata-only fix did not resolve the user's on-camera save failure.
- Obtain an authenticated, non-cacheable JSON write-session token before every
  mutation. Require a fresh runtime capability, JSON and the existing custom
  marker; keep explicit cross-site rejection and deny CORS/preflight requests.
- Rotate the OS-random token on API restart. Keep it out of URLs, logs, exports
  and persistent storage; never automatically replay an interrupted write.
- Add policy, real FastCGI transport and frontend handshake regressions.
  Upgrade the existing app and reload the GUI with Ctrl+F5. Physical-camera
  enrollment/settings acceptance remains a separate validation step.

## 0.2.2 — camera writes, native video and CPU performance

- Accept valid same-origin HTTPS mutations when internal FastCGI scheme metadata
  is absent or describes an internal HTTP hop. Keep browser Fetch Metadata,
  normalized Origin/Host authority checks, JSON/custom-header requirements and
  rejection of foreign origins. Add fixed rejection diagnostics and regression
  coverage for enrollment and settings through the real adapter.
- Separate native H.264 video from inference. Request 25 FPS at 720p by default,
  add 1080p and bounded MJPEG fallback, and retain the exact analyzed-frame mode.
  Report observed playback and analysis separately; do not draw stale browser
  boxes over independent native frames.
- Add persisted analysis FPS, CPU-thread budget, detector-size and per-frame
  identity-work settings. Defaults request 15 FPS with up to four OpenCV threads;
  actual throughput is measured, not promised.
- Keep one latest captured frame instead of accumulating a slow inference queue;
  preserve full-source landmark alignment and report stage timing and skips.
- Explain why low-quality captures cannot be enrolled. Preserve identity quality
  rules, gallery formats, registered portraits and FIFO settings during upgrade.
- Add separate ARTPEC-9 model-conversion experiments and a Larod diagnostic probe.
  The shipped recognition pipeline remains CPU-based; no DLPU acceleration or
  new biometric accuracy result is claimed by this release.

## 0.2.1 — FastCGI startup compatibility

- Fix the startup guard that rejected the AXIS-provided FastCGI endpoint before
  opening the listener, causing repeated process restarts and HTTP 503 in the GUI.
- Permit replacement of a stale socket regardless of its previous owner, an
  empty runtime placeholder, or a symlink; preserve a symlink's target.
- Verify the newly created socket and remove only that same filesystem entry
  during cleanup. Preserve nonempty data files, directories and special files.
- Add startup metadata and an explicit `FastCGI API ready` log message.
- Add real transport regression cases for preexisting endpoints, forced
  termination/restart and cleanup after a replacement endpoint is created.
- Update over the existing installation to retain application data. The
  runtime storage and gallery formats are unchanged.

## 0.2.0 — GUI and on-camera enrollment

- Add an administrator-only Open page with live frame/box synchronization, capture
  selection, enrollment, people management, configuration and delivery results.
- Capture at 1280 x 720 and map a 640-edge detector result back to the source for
  alignment; add size, eye-spacing, blur and clipping quality gates.
- Add consecutive current-match confirmation, short spatial tracks and event cooldown.
- Persist bounded capture history with FIFO up to 90 days, count and byte limits;
  keep registered reference photos separately with no automatic expiry.
- Export/import complete private identity backups, including reference portraits.
- Add native AXIS events, camera-managed MQTT forwarding and asynchronous verified-TLS webhooks.
- Add FastCGI request policy and real transport tests, private runtime integration
  tests and real localhost HTTP/TLS delivery tests.
- Version 0.2 remains CPU based. Device validation and recognition accuracy are
  tracked separately from source and SDK checks.

## 0.1.0 — enrollment scale correction

- Fix local enrollment of large close-up reference photos by limiting YuNet's
  detection image to a 640-pixel longest edge and mapping all box/landmark
  coordinates back to the larger SFace alignment image.
- Keep the enrollment detection threshold and single-face requirement; add
  synthetic regression coverage for resizing and coordinate mapping.
- This change affects the computer-side enrollment script. The installed
  version 0.1.0 camera EAP and gallery schema remain compatible.

## 0.1.0 — source preview

- Native C++ ACAP project targeting AXIS Q1728, ARTPEC-9/aarch64, AXIS OS 13.0.114.
- Local RGB frame capture, YuNet face detection, and SFace identity matching on CPU.
- Explicit `Unknown` results below the similarity threshold or for ambiguous matches.
- Private offline enrollment workflow and separate camera gallery deployment.
- Verified model downloads, Docker build tooling, and a manual GitHub Actions package build.
- Portable checks and an explicit hardware validation checklist.

This entry describes implemented source features. It does not assert that a
camera installation or an end-to-end performance test has passed.
