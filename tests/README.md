# Tests

Tests use synthetic embeddings, public model formats and localhost receivers.
They never contain personal photos, production credentials or camera addresses.

## Host dependencies

Python 3.10+, C++17 g++, pkg-config, OpenSSL, libcurl, libfcgi, OpenCV 4 and GLib
development headers. Install `requirements-enroll.txt` in a virtual environment for the
OpenCV gallery-format interoperability test. GitHub Actions installs the host
dependencies and runs these commands.

```bash
python3 -m unittest discover -s tests -p 'test_*.py' -v
for script in app/html/*.js; do node --check "$script" || exit 1; done
node --test tests/test_*.cjs
g++ -std=c++17 -Wall -Wextra -Werror -Iapp tests/test_edge_pipeline.cpp -o /tmp/test_edge_pipeline && /tmp/test_edge_pipeline
g++ -std=c++17 -Wall -Wextra -Werror -Iapp tests/test_v4_settings.cpp -o /tmp/test_v4_settings && /tmp/test_v4_settings
g++ -std=c++17 -Wall -Wextra -Werror -Iapp tests/test_photo_input.cpp -o /tmp/test_photo_input
g++ -std=c++17 -Wall -Wextra -Werror -Iapp tests/test_capture_policy.cpp -o /tmp/test_capture_policy
g++ -std=c++17 -O1 -Wall -Wextra -Werror -pthread -Iapp app/lab_runtime.cpp tests/event_dispatch_stub.cpp tests/test_capture_runtime.cpp -o /tmp/test_capture_runtime
g++ -std=c++17 -O1 -Wall -Wextra -Werror -Iapp $(pkg-config --cflags opencv4 glib-2.0) app/face_quality.cpp app/photo_enrollment.cpp app/recognition.cpp tests/test_face_quality.cpp $(pkg-config --libs opencv4 glib-2.0) -o /tmp/test_face_quality
g++ -std=c++17 -Wall -Wextra -Werror -Iapp tests/test_detection_utils.cpp -o /tmp/test_detection_utils
g++ -std=c++17 -Wall -Wextra -Werror -Iapp tests/test_identity_decision.cpp -o /tmp/test_identity_decision
g++ -std=c++17 -Wall -Wextra -Werror -pthread -Iapp tests/test_performance_utils.cpp -o /tmp/test_performance_utils
g++ -std=c++17 -Wall -Wextra -Werror -Iapp tests/test_yunet_tensor_decoder.cpp -o /tmp/test_yunet_tensor_decoder
g++ -std=c++17 -O1 -Wall -Wextra -Werror -pthread -Iapp -Itests/fakes app/larod_model.cpp tests/test_larod_model.cpp -o /tmp/test_larod_model
g++ -std=c++17 -O1 -Wall -Wextra -Werror -pthread -Iapp app/dlpu_process.cpp tests/test_dlpu_process.cpp -o /tmp/test_dlpu_process
g++ -std=c++17 -O1 -Wall -Wextra -Werror -pthread -Iapp -Itests/fakes app/larod_model.cpp app/dlpu_worker.cpp app/dlpu_process.cpp tests/test_dlpu_worker.cpp -o /tmp/test_dlpu_worker
g++ -std=c++17 -O1 -Wall -Wextra -Werror -pthread -Iapp app/dlpu_detector.cpp app/dlpu_process.cpp tests/test_dlpu_detector.cpp $(pkg-config --cflags --libs opencv4 glib-2.0) -o /tmp/test_dlpu_detector
g++ -std=c++17 -O1 -Wall -Wextra -Werror -pthread -Iapp app/lab_runtime.cpp tests/event_dispatch_stub.cpp tests/test_lab_runtime.cpp -o /tmp/test_lab_runtime
g++ -std=c++17 -Wall -Wextra -Werror -pthread -Iapp tests/test_http_api_policy.cpp -lfcgi -o /tmp/test_http_api_policy
g++ -std=c++17 -Wall -Wextra -Werror -pthread -Iapp app/http_api.cpp tests/http_api_fixture.cpp -lfcgi -o /tmp/http_api_fixture
/tmp/test_detection_utils
/tmp/test_photo_input
/tmp/test_capture_policy
/tmp/test_capture_runtime
/tmp/test_face_quality
/tmp/test_identity_decision
/tmp/test_performance_utils
/tmp/test_yunet_tensor_decoder
/tmp/test_larod_model
/tmp/test_dlpu_process
/tmp/test_dlpu_worker
/tmp/test_dlpu_detector
/tmp/test_lab_runtime
/tmp/test_http_api_policy
python3 tests/test_http_api_transport.py /tmp/http_api_fixture
```

## What these tests establish

- DLPU contract/decoder checks cover approved model identity, synthetic-data
  refusal, strict tensor bindings, bounded byte counts, signed/unsigned
  quantization, padding, source mapping and NMS. Python differential tests compile
  a small native fixture and compare it with NumPy decoding plus real OpenCV
  NMS over landscape, portrait and unusual dimensions. They use no face images.
- Fake-Larod tests exercise the real wrapper's lifetime, descriptor ownership,
  pitches/offsets, DMA synchronization, malformed metadata and failure cleanup.
  Process/worker tests exercise bounded IPC, replies, deadlines and termination.
  The detector integration fixture runs actual OpenCV preprocessing, hash checks,
  process supervision and decoding with an explicitly synthetic worker. It covers
  tensor mismatches, first-inference readiness, zero faces and CPU recovery.
  The fake service cannot establish that the real camera compiler accepts a model.
- Candidate packaging tests reject diagnostic synthetic models, corrupted hashes
  and inconsistent contracts, and prove calibration images/gallery directories
  do not enter the isolated context. Scene-collection and measurement tests use
  synthetic HTTP/state inputs; they do not connect to a real camera.
- Decision and geometry checks cover clipping, thresholds and aggregation of
  multiple templates belonging to the same identity.
- Capture-policy checks use deterministic timestamps to verify every quality
  gate, finite measurements, best-candidate selection, bounded confirmation
  windows, duplicate cooldown expiry, conservative unknown-face similarity and
  the bounded duplicate cache. Different registered IDs are never merged.
- Capture-runtime checks exercise real persistence with synthetic observations:
  poor faces never add history, the selected crop and its measurements agree,
  short track changes do not defeat duplicate suppression, and distinct faces
  at the same position do not inherit an unrelated capture. Legacy settings gain
  the new defaults while existing capture history stays intact.
- Photo-input checks reject invalid JPEG headers and excessive dimensions before
  image decoding, and validate five-landmark geometry and pose gates. Native
  OpenCV checks use synthetic pixels to verify sharpness, bounded JPEG creation,
  rejected-crop behavior and decoder interoperability. These tests do not measure
  YuNet/SFace accuracy or establish that an uploaded photograph depicts a live
  person.
- Performance checks exercise thread budgets, the single pending-frame buffer,
  immutable consumer ownership, frame replacement, failures and bounded shutdown.
- Preview checks run the shipped JavaScript transport with camera/browser
  boundaries substituted. They cover chunked MJPEG framing, size bounds, native
  H.264 selection, measured-vs-requested FPS, fallback, pause and cancellation.
  They do not establish codec support or playback speed on a physical camera.
- The runtime integration suite uses the real storage/API/decision code with an
  explicit event-dispatch test stub. It covers enrollment, backup/import,
  persistence, FIFO independence, validation, permissions and callback reentry.
  Profile tests use an explicit upload-inference callback and exercise reference
  append/removal, primary portraits, group membership, legacy reference migration
  and profile/group backup preservation.
- The request-policy suite validates methods, query decoding, write capabilities,
  cross-site protections, limits and response header safety. The transport suite
  speaks real FastCGI through a Unix socket. It covers token bootstrap, missing or
  rewritten proxy metadata, rejected mutations, other-instance/stale tokens,
  token rotation on restart, and the existing socket lifecycle tests.
- The frontend write-session suite executes the shipped transport helper. It
  checks fresh authenticated bootstrap, a single protected POST, shared timeout,
  fail-closed session errors and no automatic replay after an ambiguous failure.
- People-GUI checks exercise English profile/group controls, membership and
  filtering behavior, upload preparation and the existing protected API helper.
- The event suite compiles the real dispatcher without native AXIS APIs and
  tests HTTP results, timeout, queue bounds, reconfiguration, certificate trust
  and TLS hostname verification against temporary local receivers.
- Python tests validate legacy enrollment, safe build inputs, model integrity
  and private deployment argument handling.

Host tests do not implement or mock a successful native AXIS event service.
The SDK build verifies target compilation, linking, manifest validation and EAP
packaging. Actual VDO capture, Apache integration, overlay, native Rules events,
camera TLS, MQTT receipt, resource usage and biometric performance require
hardware tests described in [GUI_GUIDE.md](../docs/GUI_GUIDE.md).
The native host OpenCV package can differ from the camera bundle. The aarch64
build compiles the shipping inference code against its pinned OpenCV version;
accepted and rejected real-photo uploads still require camera validation.

## DLPU device measurements

The default CI EAP contains the runtime integration but no calibrated DLPU model.
Prepare representative calibration data and build with `--dlpu-candidate-dir`
before testing actual acceleration. See
[ARTPEC9_ACCELERATION.md](../docs/ARTPEC9_ACCELERATION.md) for the collector,
conversion and read-only measurement commands. Keep separate CPU and DLPU runs,
include zero/one/several-face scenes, and require a fresh `a9-dlpu-tflite` backend
for accelerated measurements. A successful fake, host interpreter or SDK test
does not establish DLPU speedup, device utilization or face accuracy.
