# Tests

Tests use synthetic embeddings, public model formats and localhost receivers.
They never contain personal photos, production credentials or camera addresses.

## Host dependencies

Python 3.10+, C++17 g++, pkg-config, OpenSSL, libcurl and libfcgi development
headers. Install `requirements-enroll.txt` in a virtual environment for the
OpenCV gallery-format interoperability test. GitHub Actions installs the host
dependencies and runs these commands.

```bash
python3 -m unittest discover -s tests -p 'test_*.py' -v
node --check app/html/app.js
node --test tests/test_api_session.cjs tests/test_live_preview.cjs
g++ -std=c++17 -Wall -Wextra -Werror -Iapp tests/test_detection_utils.cpp -o /tmp/test_detection_utils
g++ -std=c++17 -Wall -Wextra -Werror -Iapp tests/test_identity_decision.cpp -o /tmp/test_identity_decision
g++ -std=c++17 -Wall -Wextra -Werror -pthread -Iapp tests/test_performance_utils.cpp -o /tmp/test_performance_utils
g++ -std=c++17 -O1 -Wall -Wextra -Werror -pthread -Iapp app/lab_runtime.cpp tests/event_dispatch_stub.cpp tests/test_lab_runtime.cpp -o /tmp/test_lab_runtime
g++ -std=c++17 -Wall -Wextra -Werror -pthread -Iapp tests/test_http_api_policy.cpp -lfcgi -o /tmp/test_http_api_policy
g++ -std=c++17 -Wall -Wextra -Werror -pthread -Iapp app/http_api.cpp tests/http_api_fixture.cpp -lfcgi -o /tmp/http_api_fixture
/tmp/test_detection_utils
/tmp/test_identity_decision
/tmp/test_performance_utils
/tmp/test_lab_runtime
/tmp/test_http_api_policy
python3 tests/test_http_api_transport.py /tmp/http_api_fixture
```

## What these tests establish

- Decision and geometry checks cover clipping, thresholds and aggregation of
  multiple templates belonging to the same identity.
- Performance checks exercise thread budgets, the single pending-frame buffer,
  immutable consumer ownership, frame replacement, failures and bounded shutdown.
- Preview checks run the shipped JavaScript transport with camera/browser
  boundaries substituted. They cover chunked MJPEG framing, size bounds, native
  H.264 selection, measured-vs-requested FPS, fallback, pause and cancellation.
  They do not establish codec support or playback speed on a physical camera.
- The runtime integration suite uses the real storage/API/decision code with an
  explicit event-dispatch test stub. It covers enrollment, backup/import,
  persistence, FIFO independence, validation, permissions and callback reentry.
- The request-policy suite validates methods, query decoding, write capabilities,
  cross-site protections, limits and response header safety. The transport suite
  speaks real FastCGI through a Unix socket. It covers token bootstrap, missing or
  rewritten proxy metadata, rejected mutations, other-instance/stale tokens,
  token rotation on restart, and the existing socket lifecycle tests.
- The frontend write-session suite executes the shipped transport helper. It
  checks fresh authenticated bootstrap, a single protected POST, shared timeout,
  fail-closed session errors and no automatic replay after an ambiguous failure.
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
