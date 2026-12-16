# Validation record for 0.4.1 · 17 December 2026

**Device measurements below are from 0.4.0.** The 0.4.1 checks cover software behavior on the host and under emulation. Camera throughput, missed captures and image quality still need a matched device comparison.

## Operator observations on 0.4.0

The camera supplied 3840 × 2160 NV12 frames to VDO. Detection ran on the ARTPEC-9 DLPU and SFace ran on the CPU. The Balanced profile had a 15 FPS ceiling, four CPU threads and no extra tiles.

| Observation | Result |
|---|---|
| Browser H.264 playback, single reading | 3840 × 2160 at 25.1 displayed FPS |
| Analysis benchmark | 416 processed frames in 60.02 seconds, **6.93 FPS** |
| 56 sampled processing times | Median 83.2 ms, 95th percentile 265.4 ms |
| Single diagnostic reading | 90.1 ms total, 23.3 ms detection including a 4.9 ms DLPU job, 0.0 ms quality and comparison, 41.6 ms preview encoding |

Preview encoding consumed a large share of that one frame. Its cost varies, so subtracting 41.6 ms from the benchmark cannot predict the new FPS. Some saved images appeared soft despite high quality scores. These observations motivated on-demand preview and a separate focus check. They do not establish a calibrated focus threshold.

The operator supplied a signed 0.4.0 EAP of 46,879,841 bytes with SHA-256 `a606b702bf4bef8a562fcce1ec1e130d71000bceb799257324e3258f361738b4`. Its first 46,878,992 bytes match the unsigned digest recorded below. This checks payload continuity only. AXIS signature verification is separate and 0.4.1 needs its own signature.

## Software checks for 0.4.1

The unsigned `Face_Recognition_Lab_0_4_1_aarch64.eap` contains 46,893,001 bytes. SHA-256 is `812bd7a021000d1b4fe4662f68fd8219c39456e1d8f4ad807743ebb97dfcd326`. Signing will change this value. AXIS Native SDK 13.0.0 validated manifest schema 2.3.0 and built the aarch64 executable. All 49 archive paths match the signed baseline. The executable, manifest version and six web assets changed. Runtime libraries, vendor, calibrated detector, ONNX models, licenses and certificate bundle match 0.4.0.

Local checks passed for 117 Python tests, 72 JavaScript tests and 16 native test executables. ARM64 emulation exercised the executable, both ONNX models, 42 quality checks and 39 parity checks.

| Area | Evidence and limits |
|---|---|
| Detector input | Under ARM64 QEMU with OpenCV 4.14.0, selective and full conversion of synthetic UHD NV12 produced identical values for all 737,280 bytes of the quantized YuNet input. The tests also exercise padded rows, invalid buffers, fallback selection and crop boundaries. |
| Face pixels | ARM64 emulation matched 12 aligned images and their JPEGs, including edge crops, and two 128-element SFace vectors. A separate host comparison alternated selective and full conversion at the center and four corners. All 15 observations matched for alignment, normalized SFace vector, quality, focus and JPEG bytes. |
| Capture decisions | Native tests cover clear, dim and grainy patterns, noise over blur, directional motion, disabling the focus threshold, disabling storage, candidate ranking and deferred encoding. A synthetic UHD source produced an 800 × 960 crop. Patterns verify decisions under controlled conditions. Real faces and sensor noise require field testing. |
| Runtime | Host tests cover adaptive rate changes, preview demand and expiry, synchronized metadata, storage counters and CPU fallback. Larod lifecycle tests use a simulated service. Local FastCGI socket creation was denied, so socket-level verification depends on Linux CI. |
| Web UI | Chromium 156 decoded a synthetic 3840 × 2160 H.264 stream and saved a snapshot at the same dimensions without requesting synchronized JPEGs. Simulated responses exercised preview warm-up, expired boxes, recovery, zone editing, pause, privacy, mixed capture history, original JPEG proportions, CSV and benchmark export. Layout checks covered six views at five widths in English and Hebrew. |

## Pending on hardware for 0.4.1

1. Record camera model, AXIS OS, gallery size and lighting. Reproduce the 0.4.0 settings above, verify VDO dimensions and active DLPU inference, then repeat the same scene after upgrading.
2. Follow the [paired benchmark procedure](CAMERA_PIPELINE.md#compare-two-runs). Compare FPS, sampled latency, dropped frames, CPU and memory. Check when selective conversion and preview encoding actually ran. Record CPU fallback separately.
3. With consented encounters, inspect full saved crops under motion, daylight and IR. Record useful photos per encounter, missed opportunities, low-focus rejections and duplicate suppression. Evaluate false accepts and false rejects on separate labeled data.
4. Follow the [hardware acceptance checklist](CAMERA_PIPELINE.md#hardware-acceptance-checklist), including camera restart, source changes and 24-hour and 72-hour operation. Verify event delivery to the deployed AXIS, MQTT and Node-RED environment. Share only anonymized aggregate results.

---

# Validation record for 0.4.0 · 16 December 2026

## Release candidate

The unsigned aarch64 package for signing contains the same application and vendor identity as the signed 0.3.0 baseline. All 49 archive entries were inventoried against the baseline and current web asset list. No enrolled images, gallery, camera configuration or signing keys were included.

| Check | Evidence |
| --- | --- |
| Cross-build | Native SDK 13.0.0 sysroot, aarch64 GCC 14, matching OpenCV 4.14.0 headers and the shared libraries from the verified 0.3.0 EAP. AXIS `acap-build` validated schema 2.3.0 and packaged the compiled executable. |
| Models | Pinned ONNX models and SHA-256 verified calibrated YuNet model with the existing 150-image contract. No calibration images shipped. |
| ARM64 emulation | Executable help, CPU YuNet on a blank frame, 128-element SFace output from synthetic landmarks and 23 native quality and JPEG checks passed under QEMU. |
| Host suites | 115 Python and 66 Node.js tests passed. C++ suites exercised pipeline geometry, settings, quality, gallery, identity, runtime, capture, events, HTTP policy, tensor decoding and supervised workers. Larod tests used fakes. |
| Gallery | 1,000 synthetic profiles and 2,000 templates exercised the upper count limits. Actual capacity also depends on the image budget and free device space. |
| Web UI | Chromium with simulated camera responses exercised Hebrew and English layouts, mobile widths, privacy, benchmark, history search, restore preview, enrollment, routing and ROI edits. A synthetic 3840 × 2160 H.264 stream decoded and produced a 3840 × 2160 snapshot. |
| Transport | Local HTTP and TLS webhook tests passed. All 362 FastCGI request policy checks passed. Linux CI exposed a keep-alive failure when end-of-input arrived separately. The corrected reader consumes the terminator on persistent connections. A regression test splits the records across four successive requests. See [PR checks](https://github.com/Itamar-Shalev/axis-face-recognition-acap/pull/5/checks) for the Linux socket results. |

The unsigned package has 46,878,992 bytes. Its SHA-256 digest is `3b1d7b82d866d1533d29d03f1b3fb6e4d846046b46de8460dd427f18ee3cd855`. A new digest is required after signing. This build reused the pinned runtime libraries. The standard Docker build instead compiles OpenCV from source and may produce different bytes.

## Pending on hardware

Use the [0.4.0 acceptance checklist](RELEASE_0.4.0.md). No physical camera, target MQTT broker, deployed Node-RED receiver or AXIS signing service participated in these measurements. Establish UHD availability, DLPU compilation and actual throughput, accuracy and sustained uptime separately per camera and scene.

---

# Version 0.3.0 — DLPU development — 2026-12-10

## Confirmed baseline and current boundary

The user confirmed that signed version **0.2.4 works on AXIS Q1728,
P3288-LVE and Q6355-LE**, all reported as AXIS OS 13.0.114. The earlier Q1728
reports confirmed settings/enrollment writes and improved capture behavior.
These are user-reported installation and basic-operation results, not controlled
DLPU, biometric-accuracy, throughput or long-duration measurements.

The signed baseline is published as
[v0.2.4](https://github.com/Itamar-Shalev/axis-face-recognition-acap/releases/tag/v0.2.4),
from source `5444454f17da02948f405805f6932a3c37d1b01e`. Its
[manual build](https://github.com/Itamar-Shalev/axis-face-recognition-acap/actions/runs/48433343893)
passed. The signed EAP SHA-256 is
`1505f712243f0e18751e35356e7b36f19a927b2fa7e04517926b121002ff054c`.
This CPU baseline is separate from the new 0.3.0 source and any later package.

Version 0.3.0 implements supervised Larod inference, candidate validation,
quantized YuNet decoding and explicit Auto/CPU/DLPU-required modes. SFace and its
gallery format remain unchanged. The default CI package has **no calibrated
DLPU candidate**, so Auto uses CPU fallback. No camera compiler success or speedup
is claimed until a representative-image candidate is installed and measured.

## Host evidence and required target evidence

| Layer | Evidence / remaining work |
| --- | --- |
| YuNet contract, quantization and decoder | 565 standalone checks passed locally, including all 256 input values at two scales |
| Independent postprocessing comparison | Four differential cases passed against NumPy and actual OpenCV NMS: landscape, portrait, odd dimensions and unsigned tensors |
| Contract export and packaging | Nine metadata tests and eleven tooling tests passed locally; synthetic candidates, hash/contract mismatch, runtime size limits and private-data copying are covered |
| Updated converter | YuNet synthetic host smoke rerun completed and exported the runtime contract; output remains diagnostic-only |
| Larod lifecycle and supervision | Fake-Larod and process/IPC regression suites cover owned resources, malformed replies, deadlines and failure handling; they do not exercise the real accelerator |
| Source and target package | Use the final source commit's Actions result and inspected artifact checksum; successful compilation does not establish hardware inference |
| Representative calibration | Required: 100–200 varied camera-scene images, with separate held-out validation scenes |
| ARTPEC-9 compilation and model execution | Not yet measured for the new candidate on any of the three cameras |
| Face accuracy, CPU/memory and speedup | Not established; collect comparable CPU/DLPU evidence before making a claim |

The model is reported active only after a real worker job and successful decoding.
Model load and manifest permission alone never set DLPU-active status. Auto
continues CPU detection while loading or after failure; DLPU-required mode pauses
analytics instead. The independent native preview and API remain usable during
ordinary worker failures. The five-minute load and three-second job deadlines
contain userspace worker/service stalls, not whole-device/kernel failures.

## Device acceptance for an accelerated candidate

1. Record source commit, package SHA-256, candidate model hash, exact camera/OS,
   stream configuration and other active applications. Keep a gallery backup.
2. Start in CPU mode and verify existing people, groups, portraits, settings,
   capture quality, enrollment and native video. Measure a comparable baseline.
3. Select Auto, observe preparation, and wait for actual `a9-dlpu-tflite` readiness.
   Keep the compiler error if it falls back; do not count that run as accelerated.
4. Compare detection boxes and five landmarks against CPU on held-out scenes;
   test distance, pose, lighting, motion, empty scenes and concurrent faces.
5. Measure zero-, one- and several-face operation separately. Use
   `scripts/measure_acceleration.py --require-dlpu` for the accelerated run and
   inspect fallback, stale-state and restart findings. The report samples API
   state; it does not record every analyzed frame or measure biometric errors.
6. Check real matched/unmatched identity outcomes. Although SFace is unchanged,
   different detector landmarks can alter alignment and comparison scores.
7. Verify capture FIFO, saved settings, profile upload, AXIS Rules, receiver-side
   webhooks/MQTT, app restart and camera reboot. Observe sustained resource use.
8. Test a missing/rejected candidate: Auto must report CPU fallback; DLPU required
   must pause analysis, and selecting CPU must recover without changing people.

Collection, conversion, package and measurement commands are in
[ARTPEC9_ACCELERATION.md](ARTPEC9_ACCELERATION.md). Calibration images, personal
labels, credentials and gallery exports remain private and are not public CI
attachments. A new EAP requires its own signature for normal AXIS OS 13 deployment.

---

# Historical version 0.2.4 — clear captures and people management — 2026-12-10

The following records the original implementation and acceptance plan. The later
user confirmation of basic operation on three cameras is recorded above.

## Evidence and scope

The user confirmed that camera version 0.2.3 successfully saves registered
people and settings. Their screenshots show a connected Q1728 with two people,
six references and more than 500 captures. Many saved crops are explicitly
marked `Quality check` with blur, small-face or insufficient-eye-distance reasons.
Itamar's legacy embedding references have no associated portrait, while a newer
GUI-enrolled profile has one. This is the reported hardware evidence; no direct
camera connection is available in the build environment.

## Implemented change

- Gate persistence on usable embeddings and all recognition/capture quality
  checks. Select the best of consecutive qualifying observations and use a
  bounded cross-track duplicate cache. Existing history is not purged by upgrade.
- Add landmark consistency/severe-pose checks and skip encoding rejected crops.
- Add authenticated profile-photo upload, bounded JPEG header validation before
  decoding, exact-one-face enrollment and shared inference scheduling. Add primary
  portrait/reference controls and user-defined multi-membership groups.
- Migrate legacy embedding-only galleries without losing templates. Backups carry
  groups, memberships, aligned reference metadata and primary portraits. Failed
  uploads/validation do not mutate the active gallery.
- Preserve the 0.2.3 write-session transport and the independent native preview.

## Validation boundaries

Portable suites cover quality gating, best-frame selection, duplicate suppression,
state persistence, gallery migration/backup, upload transaction failure paths,
groups, browser interactions and authenticated HTTP body limits. Native OpenCV
host tests exercise quality measurement, JPEG encoding/decoding and predecode
rejection; the target build compiles the actual SFace/YuNet photo path into the
AArch64 package. Refer to the delivered CI and package verification reports for
actual results and the exact source commit.

The synthetic geometry/quality fixtures are not a recognition-accuracy benchmark.
No percentage reduction in capture count, on-device upload latency or new-version
camera acceptance is claimed from these tests. The installed models still run
on the CPU; this change does not activate the DLPU.

## Device acceptance for this update

1. Export the existing gallery, install as an upgrade, refresh with Ctrl+F5 and
   verify 0.2.4 plus the previous names/template counts.
2. Keep one person in view: qualified captures should be spaced by the duplicate
   interval. Turn away/move out of focus: rejected observations should not add
   new capture JPEGs. Test two different people in the same scene.
3. Upload one clear photo into an existing photo-less profile; verify the new
   reference count and portrait, switch the primary photo and reload the page.
   Upload a blurred or multi-person photo and check that the profile is unchanged.
4. Create two groups, assign a person to both, filter the gallery and rename a
   group. Restart the app and verify names, memberships and primary portraits.
5. Export a new backup and restore it on a test/spare camera, then verify all
   references and group memberships. Keep the original backup until validated.
6. Confirm native video and settings/enrollment writes continue to work. Observe
   the app's CPU/load and actual detection quality in the intended scene.

---

# Historical version 0.2.3 — write-session compatibility — 2026-12-10

## Hardware report and reproduced failure modes

The user confirmed 0.2.2 is installed and supplied a new enrollment screenshot
showing `Cross-origin requests are not allowed`. Thus the 0.2.2 on-camera save
acceptance test failed. No raw FastCGI environment or rejection reason was
provided; the screenshot does not establish which header was missing/rewritten.

The 0.2.2 policy still rejects writes when Fetch Metadata is missing and the
FastCGI scheme is internal HTTP/unknown, or when Host/SERVER_NAME describes an
internal endpoint. Both cases are now reproducible regression inputs. A browser
certificate warning alone does not prove Fetch Metadata is absent.

## Change and security boundary

Before each mutation the GUI reads authenticated `GET api.cgi?op=session` and
submits its 256-bit OS-random runtime token in `X-FaceLab-CSRF`. The API requires
this token for every POST before reading its body or calling the handler. The
token rotates on API restart; session reads do not rotate it or disrupt other
tabs. It is never persisted, logged, placed in URLs or exported.

Apache's existing administrator access rule still authenticates the route. Its
JSON response is non-cacheable and non-executable, uses same-origin resource
policy, and grants no CORS access. Browser SOP prevents a different origin from
reading the capability. Explicit cross-site/same-site Fetch Metadata, null or
malformed Origin, non-JSON bodies, missing custom markers and missing/wrong
tokens remain rejected. No Forwarded/X-Forwarded metadata is trusted. A valid
token provides the independent proof needed to tolerate backend Host/scheme
ambiguity. Other read-only operations retain their existing origin checks.

The frontend fetches a fresh token for each mutation and applies one bounded
deadline to bootstrap and POST. It does not automatically repeat a failed write,
because a lost response may follow an already committed mutation.

Reference: [OWASP CSRF prevention](https://cheatsheetseries.owasp.org/cheatsheets/Cross-Site_Request_Forgery_Prevention_Cheat_Sheet.html)
describes tokens returned in JSON and sent through custom request headers, and
the compatibility limits of relying on intermediary-forwarded request metadata.

## Validation and device acceptance

- Local policy suite: 280 checks passed.
- Frontend: 10 write-session and 10 existing preview tests passed.
- Native fixture compiles with warnings treated as errors. Local Unix-socket
  listeners are unavailable, so the full transport suite runs in GitHub CI.
- Transport cases include settings/enroll through missing/rewritten metadata,
  unchanged mutation counts after rejection, tokens from other runtimes,
  rotation on the same API object's restart, and existing socket lifecycle cases.
- See the final Actions run and package verification report for actual SDK and
  transport results. No camera-side save success is claimed from host tests.

Upgrade over 0.2.2, refresh with Ctrl+F5, register an eligible capture, save a
changed setting, reload and confirm both persist. If a request is still rejected,
capture the new fixed `API request rejected` reason without credentials or tokens.
Video, inference, gallery format and retention policy remain as in 0.2.2.

---

# Historical version 0.2.2 — writes, video and performance — 2026-12-09

## Observed problem and scope

The user reported that 0.2.1 now starts. Camera screenshots show a connected
API, capture history and a loaded identity, but both enrollment and settings
return `Cross-origin requests are not allowed`. The screen also reports CPU
analysis at about 3 FPS and a 321 ms latest analysis in an empty scene.
These are user-provided observations, not a controlled throughput benchmark.

The 0.2.1 request adapter derived the external scheme from FastCGI environment
variables. It could classify an HTTPS browser request as HTTP if the camera's
internal handoff omitted or changed those values. The exact CGI environment on
this camera has not been captured. The new regression reproduces that mismatch
and the patch accepts a browser-controlled `Sec-Fetch-Site: same-origin` signal
while still validating Origin syntax and normalized host/port. Foreign origins,
cross-site metadata, malformed origins and invalid mutation headers remain
rejected. The app does not trust arbitrary forwarded headers.

Native H.264 video now uses the documented camera endpoint independently of
inference. Exact analyzed-frame mode remains available. CPU settings, latest-frame
handoff and timing are implemented as described in [GUI_GUIDE.md](GUI_GUIDE.md).
The changes do not establish a 25 FPS camera result or a 15 FPS inference result.

## Release checks and remaining hardware checks

The local runtime suite passes 175 integration checks and the new frame-handoff
suite passes 18 checks. Python enrollment/build/event checks pass 23 tests.
Request-policy cases and the real transport suite cover the HTTPS handoff
regression. The preview transport suite exercises fallback, framing bounds,
observable playback state and cancellation with substituted browser/camera
boundaries. See Actions for the exact final-commit SDK and transport results.

The EAP must still be installed and checked on the Q1728: save a setting, register
an eligible capture, verify native playback, compare one-face inference metrics,
and restart to check persistence. No physical-camera latency, CPU utilization,
biometric error rate, native-video throughput or DLPU acceleration is certified
by host tests. The optional model conversion and standalone Larod probe have
separate limitations in [ARTPEC9_ACCELERATION.md](ARTPEC9_ACCELERATION.md).

## Earlier version 0.2.1 startup fix — 2026-12-09

User-provided Q1728 / AXIS OS 13.0.114 screenshots confirm that version 0.2.0
installed and its static GUI opened, but the process repeatedly exited with
`The FastCGI socket path is not an application-owned socket`. API requests
returned HTTP 503. This is a failed hardware acceptance test, not a functioning
on-camera GUI result.

The error was emitted by our pre-bind `lstat`/UID guard. It establishes that a
preexisting endpoint was rejected; it does not identify the entry's type or UID.
The [official AXIS example](https://github.com/AxisCommunications/acap-native-sdk-examples/blob/main/web-server/http-requests-using-fastcgi/app/fastcgi_example.c)
opens the platform-supplied `FCGI_SOCKET_NAME` directly. Upstream libfcgi replaces
that pathname before binding a new Unix socket.

Version 0.2.1 permits a stale socket regardless of its old UID, a zero-length
placeholder and a symlink without following its target. It verifies the newly
created socket, keeps camera-admin authentication and request-origin checks,
and only unlinks its own recorded device/inode during cleanup. Nonempty data
files, directories and special files are still protected.

New transport cases cover these startup forms, forced termination/restart,
another UID's stale socket, preservation of symlink targets and replacement
inodes, plus the existing partial-request/shutdown cases. The foreign-UID test
reports a skip explicitly if passwordless sudo is unavailable on a host.

Build/CI results and the exact package checksum are recorded after verification.
Installation and API startup of 0.2.1 on the actual Q1728 remain pending.

Upgrade over 0.2.0 rather than uninstalling. Look for `FastCGI API ready` and
`Face Recognition Lab 0.2.1` in fresh App log entries, then verify live frames and
the existing gallery. Restarting the camera or changing recognition thresholds
does not fix the 0.2.0 startup guard.

---

# Historical version 0.2.0 validation — 2026-12-09

Implemented source: camera GUI, full-source alignment, quality gates, on-camera enrollment, private reference photos, FIFO, backups, AXIS events, webhooks and camera-managed MQTT.

- Host Python suite: 23 checks passed, including real localhost HTTP/TLS delivery.
- Host runtime integration: 135 checks passed for enrollment, gallery backup/import and restart, FIFO/reference separation, validation, permissions and callback reentry passed.
- FastCGI request policy: 134 checks passed. All 53 real FastCGI Unix-socket transport checks passed in CI, including stalled body, pre-header, partial-parameter and persistent-connection shutdown.
- Browser tests with synthetic API fixtures passed live frame sequencing, enrollment, settings, backup import/export, responsive layout, errors, safe name rendering and keyboard interaction.
- Native SDK package build: passed in both the PR compilation check and the vendor-specific manual package build. The actual SDK 13 headers and aarch64 libraries compiled and linked the full app, including AXIS Event, curl and FastCGI.
- Q1728 version 0.2.0 installation and static GUI: observed; **API startup failed on the camera**, as documented above. Native events, MQTT receiver and sustained performance remain unverified.
- Biometric error rates, liveness and DLPU acceleration: **not validated / not implemented**.

The device acceptance steps are in [GUI_GUIDE.md](GUI_GUIDE.md). Do not reuse the older 0.1 detection benchmark as a 0.2 performance claim.

## Verified 0.2.0 installation artifact

The [PR validation run 48186873906](https://github.com/Itamar-Shalev/axis-face-recognition-acap/actions/runs/48186873906)
and [vendor-specific build 48186918310](https://github.com/Itamar-Shalev/axis-face-recognition-acap/actions/runs/48186918310)
passed for source commit `791c48440b4d35c19fcdc3fdc432ec90cfdf7a34`.
The tested implementation was merged through [PR #1](https://github.com/Itamar-Shalev/axis-face-recognition-acap/pull/1).

| Item | Verified result |
| --- | --- |
| Package | `Face_Recognition_Lab_0_2_0_aarch64.eap` |
| Package bytes | 46,520,087 |
| EAP SHA-256 | `10076f0714408bfecde678b44d3ede361d1fda69ba264a3c305fcce299ec3f10` |
| SDK / target | ACAP Native SDK 13.0.0 / ELF64 AArch64 |
| Vendor fields | Exact supplied signing-service vendor and vendor ID, checked in the packaged manifest |
| Open / API | `settingPage: index.html`; administrator-only static directory and FastCGI `api.cgi` |
| GUI files | All three packaged assets exactly match the published source |
| Public models | YuNet and SFace SHA-256 values match the pinned model manifest |
| Dependencies | OpenCV image codecs, model/dependency licenses and public CA bundle included |
| Runtime data | No private gallery, captured/reference photographs or device credentials included |
| Signature | Unsigned development package; official signing is a separate operation |

The downloaded Actions ZIP matched its separately reported artifact digest before
extraction. The EAP digest above was then checked against `SHA256SUMS`. Archive
paths, library symlinks, binary architecture, manifest, models and assets were
inspected without executing the camera binary. A future signed EAP will have a
different checksum and must be recorded separately.

The initial version 0.2 CI run exposed a shutdown hang during a stalled FastCGI
request. The server now registers each accepted socket before parsing headers
and cancels blocking I/O through an owned duplicate descriptor. The regression
tests retain their original shutdown deadlines and passed against libfcgi.

No camera execution, end-to-end broker receipt, measured recognition error rate
or sustained device-performance result is inferred from these build and archive
checks. The 0.1 gallery migration and GUI workflow require confirmation on the
actual Q1728 after upgrading.

---

## Historical version 0.1 record

# Validation status

This document separates implemented source from validated execution.

| Layer | Status |
| --- | --- |
| Python syntax and portable enrollment/build tests | Passed: 21 tests, including OpenCV JSON interoperability and enrollment geometry |
| Portable C++ configuration, geometry and identity-decision tests | Both suites compiled with warnings as errors and passed |
| Model file size and SHA-256 verification | Both public model files verified locally |
| OpenCV JSON gallery interoperability | Checked using OpenCV 4.14 |
| Model inference on a development computer | YuNet detection, SFace embedding, and local enrollment passed using an upstream sample image |
| ACAP SDK 13 target compilation | Passed: aarch64 compilation, linking, manifest validation and EAP packaging in GitHub Actions |
| EAP installation on AXIS Q1728 / OS 13.0.114 | Confirmed by user report and Apps screenshot on 2026-12-08 |
| On-camera face detection and video boxes | Confirmed in user-provided video screenshot and short App log excerpt |
| On-camera recognition and sustained performance | Pending camera test |

Portable tests do not validate target compilation or camera behavior. The SDK
build passed, and the first camera smoke test exercised runtime library loading,
RGB capture through VDO, face detection and blue video boxes. SSH gallery upload,
named identification, other image configurations and sustained operation remain
unverified on the camera.

Development-computer inference was exercised with OpenCV 4.14.0 and the exact
checksum-pinned public models. The test used OpenCV's public sample image,
assigned a neutral fixture label, and kept the image and generated template
outside the repository. This checks that the inference/enrollment pipeline
executes; it is not a face-recognition accuracy evaluation.

Observed host smoke-test output: one detected face, a 128-component embedding,
cosine similarity 1.0 against the same reference, and no detections in a blank
image. Self-matching checks pipeline consistency only.

## Close-up enrollment regression: 2026-12-09

The previous enrollment script was reproduced on three user-supplied close-up
portrait copies using OpenCV 4.14.0 and the pinned models. Detecting on images
with a longest edge of 1600 pixels produced zero accepted faces in all three
cases at the default 0.9 detection threshold. At a longest edge of 640 pixels,
each copy produced exactly one accepted detection at the same threshold.

The revised script uses a separate bounded detection image and maps its box and
all five landmarks to the larger reference image for SFace alignment. A full
host-side enrollment run then validated all three references and saved a
schema-valid gallery with three 128-component templates. The temporary gallery
was removed after verification. The source images and biometric templates were
not added to the repository.

Five synthetic geometry tests cover bounding portrait/landscape inputs, no
upscaling, coordinate rounding, all box/landmark fields, confidence preservation
and non-mutation of the input detection. The complete Python suite passed.

This verifies the revised computer-side enrollment path on the supplied copies.
It does not establish recognition accuracy, Windows execution of the revision,
or successful gallery upload and named recognition on the camera. The installed
0.1.0 EAP and gallery schema are unchanged. The 50-pixel minimum face size is
measured on the smaller detection image, so enrollment should use clear
portraits rather than small faces in wide scenes.

## First SDK build

[GitHub Actions run 47715419141](https://github.com/Itamar-Shalev/axis-face-recognition-acap/actions/runs/47715419141)
passed for commit `6ef47ad16530df5172d5510a56c1189e74bdb0de`. Both the portable
checks and the aarch64 cross-compilation job succeeded. The build compiled
OpenCV and both application source files, linked the executable, validated the
manifest, and created `Face_Recognition_Lab_0_1_0_aarch64.eap`.

That automatic build used a synthetic vendor ID solely for compilation and
packaging validation. Its EAP was discarded intentionally. It is not an
installation artifact for a camera. The manual artifact job was skipped as
expected in this push-triggered run.

## First development EAP

[GitHub Actions run 48088011640](https://github.com/Itamar-Shalev/axis-face-recognition-acap/actions/runs/48088011640)
passed for commit `1a9ed0d25ba93a56c62211edf4e8749817ff28db`.
The manual build used the vendor ID from the camera's installed Developer Mode
app and uploaded the `face-recognition-acap-aarch64` artifact.

The artifact contains `Face_Recognition_Lab_0_1_0_aarch64.eap`, package license
text and `SHA256SUMS`. The downloaded EAP checksum was verified against
`SHA256SUMS`, and its manifest vendor ID was checked against Developer Mode.
The executable was confirmed as 64-bit ARM, and both embedded model checksums
matched the pinned public models.

EAP SHA-256: `189c7f15c4b0ffdeccb660671dd4b17def1dc4fa22598f17449a84da99d8cb07`

The camera smoke test below used the development package supplied from this build.

## First camera test

### Observed detection-only result: 2026-12-08

Evidence consists of the user's installation/startup confirmation, an Apps
screenshot showing version 0.1.0 running, a video screenshot with a blue face box,
and an App log excerpt spanning approximately 58 seconds. This is evidence from
user-provided screenshots, not a direct remote measurement session. The supplied
EAP was built from commit `1a9ed0d25ba93a56c62211edf4e8749817ff28db`.
The target firmware was reported as AXIS OS 13.0.114.

The log reports:

- Gallery: 0 people and 0 reference templates; detection-only mode.
- Capture: RGB 640 × 360, pitch 1920, requested 3 FPS, one OpenCV thread.
- Face counts: 0 or 1, with corresponding displayed counts.
- Processed FPS: 2.65 in the initial window, then 2.98–3.02 in the shown windows.
- Mean inference/overlay processing time: approximately 288–296 ms.
- No application error or stop message is visible in the supplied excerpt.

These timing values are from detection-only operation with no enrolled people.
They do not establish the speed of SFace identity extraction and comparison,
long-term stability, CPU utilization, or end-to-end video latency. Recognition
performance must be measured again after loading a gallery.

The video screenshot shows a 4K/25 FPS camera capture mode; the application's
640 × 360/3 FPS request is a separate analytics stream. The Apps screenshot also
shows Image Health Analytics, Object Analytics and Tailscale running. Resource
utilization was not provided.

Only these technical observations are recorded publicly. The source screenshots,
camera address and serial number, and any face imagery are not included here.

### Remaining camera validation

Record the date, Git commit, EAP checksum and exact camera firmware for each test.

1. Confirm the unsigned EAP installs with the camera's Developer Mode vendor ID. **Confirmed in the first smoke test.**
2. Start with no gallery. Confirm blue face boxes and the explicit detection-only log. **Confirmed in the first smoke test.**
3. Enroll the owner locally and upload the gallery using the app SSH account.
4. Restart the app. Confirm the number of people/templates in App log.
5. Test enrolled faces, unregistered faces, different angles and a no-face scene.
6. Confirm names only appear above threshold and unclear matches return Unknown.
7. Check green/orange/blue boxes against the documented meaning.
8. Confirm empty scenes remove prior boxes.
9. Stop the app and verify the overlay clears and video continues normally.
10. Compare requested capture FPS with the reported **processed FPS** under
    one-face and several-face conditions. Record CPU/memory and other active apps.
11. Test camera rotation after the baseline succeeds; record any coordinate mismatch.
12. Leave the app running and inspect logs/resource use for accumulation or stalls.

## Hardware test results

| Measurement | Result |
| --- | --- |
| Date / commit | 2026-12-08; supplied EAP source `1a9ed0d25ba93a56c62211edf4e8749817ff28db` |
| Camera / firmware | AXIS Q1728 / 13.0.114 (user-reported target) |
| EAP SHA-256 | `189c7f15c4b0ffdeccb660671dd4b17def1dc4fa22598f17449a84da99d8cb07` |
| SDK build | Passed: manual run 48088011640, commit `1a9ed0d25ba93a56c62211edf4e8749817ff28db` |
| Installation | User confirmed; version 0.1.0 shown running in Apps |
| Detection / recognition | Detection and blue boxes confirmed; named identification pending |
| Detection-only processed FPS | Initial window 2.65; subsequent shown windows 2.98–3.02, with 0 or 1 face |
| Mean detection/overlay processing time | Approximately 288–296 ms in the supplied log excerpt |
| One-face recognition processed FPS | Pending enrollment and measurement |
| Five-face processed FPS | Pending measurement |
| CPU / memory / other apps | CPU and memory unmeasured; Image Health Analytics, Object Analytics and Tailscale shown running |
| Shutdown / restart | Pending |

## How to report a problem

Include the error text, camera model, OS, commit and whether the issue occurs
during build, installation, startup, enrollment or inference. Remove camera
addresses, credentials, OAK values, personal names and biometric galleries from
public issue attachments. A reproduction should use synthetic data where possible.
