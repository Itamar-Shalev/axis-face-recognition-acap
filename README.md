# Face Recognition Lab for AXIS ACAP

**A native camera application with a live interface, on-camera enrollment, a private identity gallery, and event integrations.**

By [Itamar Shalev](https://github.com/Itamar-Shalev) · [User guide](docs/GUI_GUIDE.md) · [Events and MQTT](docs/EVENTS.md) · [Build and distribution](docs/DISTRIBUTION.md) · [Validation](docs/VALIDATION.md)

[מדריך התחלה מהירה בעברית](docs/QUICKSTART_HE.md)

## Version 0.2.4

Open **Apps → Face Recognition Lab → Open** in the camera. Detect faces, inspect
model scores and image quality, select captures to register people, manage the
gallery, and configure recognition and retention without a separate computer-side
enrollment workflow.

| Area | Implemented behavior |
| --- | --- |
| Live view | Independent native H.264 camera stream, bounded MJPEG fallback, and a separate analyzed-frame mode with exact frame-sequence boxes and scores |
| Captures | Save only clear, qualified faces; select the best of consecutive observations and suppress repeated identities/crops across short tracking gaps |
| People | Direct photo upload inside profiles, reference management, primary portrait selection, names, multiple named groups, export and restore |
| Settings | CPU thread budget, requested analysis rate, detector size and identity work cap; thresholds, quality gates, confirmations, capture/event intervals and storage limits |
| Events | Native AXIS Rules events, a richer MQTT-compatible event, and asynchronous HTTP/HTTPS webhooks |
| Retention | FIFO history, maximum 90 days, with count and byte limits; enrolled reference images do not expire automatically |
| Integration feedback | Actual AXIS event-service acceptance and webhook results; MQTT connection/publication checked through the camera APIs |
| Authentication | Camera administrator account, camera Apache/FastCGI, same-origin request protection; no separate public server port |

### Target and current limits

| Item | Value |
| --- | --- |
| Initial camera | AXIS Q1728 |
| Hardware / architecture | ARTPEC-9 / `aarch64` |
| AXIS OS / SDK | OS 13.0.114–13.x / ACAP Native SDK 13.0.0 |
| Package | `face_recognition`, version `0.2.4` |
| Models | Pinned OpenCV YuNet and SFace ONNX models |
| Execution | On-camera CPU; default up to 4 OpenCV threads, bounded by available cores; **the installed recognition pipeline does not use the DLPU** |
| Source / detector | Request 1280 × 720 RGB; detector longest edge configurable as 320, 480 or 640, default 640; landmarks mapped back for full-source alignment |
| Work limit | Up to 32 displayed faces; identity extractions configurable from 1 to 20 per frame, default 5, largest usable faces first |
| Analysis rate | Request 15 FPS by default, configurable 1–15; actual measured throughput depends on face count, camera load and settings |
| Preview rate | Native stream requests 25 FPS independently of analysis; camera capture mode, network and browser determine the achieved rate |

This is an independent project under active development. The user confirmed
on-camera enrollment and settings writes work in 0.2.3 on the Q1728. The 0.2.4
capture policy, profile uploads and groups require a device acceptance test of
their own; a successful SDK build does not measure recognition accuracy.
See the dated [validation record](docs/VALIDATION.md).

## Install and open

1. Obtain an EAP built for your signing vendor or your camera's Developer Mode vendor ID.
2. Back up your existing gallery before an upgrade. For the original Python workflow,
   keep the private `gallery.json` already on your computer. Version 0.2 can export a
   complete private identity backup, including its enrolled reference images.
3. In the camera, choose **Apps → Add app** and select the EAP. Start **Face Recognition Lab**.
4. Click **Open** and sign in with a camera administrator account if prompted.
5. In **Live overview**, verify that native video plays and the application reports
   measured analysis FPS separately. Use **Analyzed frames** to inspect exact
   frame/box alignment and scores.
6. In **Face captures**, select clear captures of one person, choose **Register selected**, enter
   the person's name and save. Later accepted matches display the name in the GUI.

The normal GUI workflow requires no Python, Docker or SSH on the viewing computer.
A gallery created by the original `scripts/enroll.py` remains compatible and is
assigned persistent IDs at first load. After upgrading, use the GUI to manage
references and portraits. The updated Python enrollment tool preserves modern
group/reference metadata when appending, but it does not upload a GUI backup's
portrait files through the legacy SSH gallery-only workflow.

**Installing on another camera:** the EAP contains application code and public
models, not your gallery, IP address or credentials. On AXIS OS 13, installation
without Developer Mode requires a signed EAP. Non-TIP developers can use the
[official ACAP Signing Service](https://developer.axis.com/acap/how-to-guides/service-portal/acap-application-signing/).
The account-specific vendor name and vendor ID must match the package. A second
ARTPEC-9 camera must also meet the OS/API requirements and pass a device test;
the processor name alone is not universal compatibility certification.

## What the scores mean

**Detection score** is YuNet's score for a face candidate. **Similarity** is a
cosine comparison against the registered SFace templates. The UI may scale them
for a percentage-style display, but neither is a measured identification accuracy
or a calibrated probability that a person is who the application says they are.

| State | Meaning |
| --- | --- |
| Recognized / green | Current usable face passed the identity threshold and other-person margin for the configured consecutive observations |
| Unknown / orange | Usable face received no accepted registered match; this does not establish that it is a globally new person |
| Pending / blue | Waiting for enough consecutive current observations |
| Low quality / blue | Too small, blurred, clipped, invalid landmarks, or not evaluated within the per-frame processing limit |

The app never keeps a previous name on a currently failing comparison merely to
make the UI appear stable. Brief spatial tracks help consecutive confirmation;
they are not persistent identity tracking across visits. There is no liveness or
anti-spoofing feature. Validate your actual scene before using identity events in
operational decisions.

## Private storage and FIFO

All runtime data is under the application's `localdata/`, separate from the
packaged `html/` web directory:

| Data | Lifetime |
| --- | --- |
| `captures/` | FIFO: expires by age, count, storage capacity, or free-space reserve |
| `gallery.json` and `people/` | Retained until explicit person deletion, gallery replacement, app uninstallation or device data reset |
| `settings.json` | Persistent settings; webhook bearer token never returned by the GUI API |
| `events.json` | Latest 500 events; buffered writes, latest 100 shown in the GUI |

Defaults are **90 days**, **2,000 captures**, and **128 MiB** of capture history.
Whichever limit is reached first removes the oldest captures. A 32 MiB free-space
reserve can stop capture saving earlier. These are maximum retention limits,
not a promise to retain three months on limited flash. Configure the capacity
for your actual rate and check the storage meter. This version stores app-private
history on internal app storage; it does not automatically place it on an SD card.

Registered references are copied into `people/`. Clearing the history does not
remove those copies or their embeddings. Keep periodic private backups; “no
automatic expiry” does not protect against uninstallation, storage failure or a
factory reset. Backups contain biometric data and must not be committed to GitHub.

## Events

- **AXIS Rules:** Face present (stateful), Recognized and Unknown (stateless, quality
  and confirmation gated, with per-track cooldown).
- **MQTT:** richer recognition events are forwarded by the camera's native MQTT
  publisher. Configure the broker in **System → MQTT**, then use the app's MQTT
  controls to check status and enable its event filter while preserving existing
  publications. Broker delivery is not inferred from AXIS event-service acceptance.
- **Webhook:** JSON POST with an optional bearer token, a bounded queue, TLS chain
  and hostname verification, timeouts and explicit sent/failed/dropped results.
  No automatic retry is used; the receiver can deduplicate by event ID.

Event payloads contain identity labels and scores, not images or embeddings.
Full topics, schema and examples: [Events and MQTT](docs/EVENTS.md).

## Build from source

Docker Desktop with Linux containers, Python 3.10+ and an internet connection are
needed on the build computer. The SDK image cross-compiles the target binary.

```powershell
git clone https://github.com/Itamar-Shalev/axis-face-recognition-acap.git
cd axis-face-recognition-acap
py scripts/build.py --vendor-id YOUR_VENDOR_ID
```

For signing, use the exact account-specific vendor values returned by AXIS:

```powershell
py scripts/build.py --vendor-id YOUR_VENDOR_ID --vendor "Exact portal vendor name"
```

The build verifies both model checksums, creates a public-input-only Docker
context, cross-compiles OpenCV and the app, validates the manifest and writes
`dist/*.eap`, license text and `SHA256SUMS`. It never includes `private/`, camera
configuration, gallery templates or captured photos.

Alternatively, open **Actions → Check and build ACAP → Run workflow**, enter the
vendor ID and optional exact vendor name, and download the artifact after the
package job succeeds. Automatic push/PR builds use a synthetic vendor ID and
discard their packages. Manual builds create the installable development EAP;
signing remains a separate official service operation.

### Source organization

| Path | Purpose |
| --- | --- |
| `app/face_detection.cpp` | VDO ownership, full-source alignment, quality measurements and native video boxes |
| `app/lab_runtime.cpp` | Private storage, gallery migration, track confirmations, FIFO, backups and API semantics |
| `app/http_api.cpp` | Authenticated FastCGI adapter, request limits, origin and method validation |
| `app/event_dispatch.cpp` | Native event declarations and independent bounded webhook delivery |
| `app/html/` | Offline browser GUI; no external scripts, fonts or CDN |
| `app/recognition.cpp` | Pinned SFace verification and normalized embedding extraction |
| `scripts/` | Isolated builds, model download and the optional legacy enrollment tools |
| `tests/` | Runtime, transport, decision, packaging and real local HTTP/TLS tests |

The persisted GUI settings are authoritative for performance, detection and
matching. The legacy CLI arguments remain accepted for compatibility; use
**Settings** to change analysis FPS, CPU threads, detector size and identity work
cap. NMS and model paths remain build/developer settings. Capture uses a bounded
latest-frame handoff: an overloaded analyzer skips superseded frames instead of
building an increasingly delayed queue. Stage timings and skipped-frame counts
describe actual work; a requested FPS value is not a throughput guarantee.

Native video and analyzed-frame mode serve different purposes. Native video is
independent of CPU inference and does not receive unsynchronized browser-drawn
boxes. Native camera overlays, when present, still update at the analytics rate.
The analyzed-frame mode retains exact image/box sequencing and therefore runs at
the achieved analysis rate. See [the GUI guide](docs/GUI_GUIDE.md).

## Development and validation

See [test commands](tests/README.md), [GUI acceptance steps](docs/GUI_GUIDE.md)
and the [validation record](docs/VALIDATION.md). Tests use synthetic embeddings,
public model fixtures and local test receivers; they do not contain private faces.
The app does not identify people who have not been explicitly enrolled.

Planned work after device acceptance: sustained multi-camera tests, measuring
false matches and missed matches in realistic scenes, storage options for longer
histories, and an ARTPEC-9 DLPU model pipeline with its own validation. Conversion
experiments and a standalone Larod probe are documented in
[ARTPEC9_ACCELERATION.md](docs/ARTPEC9_ACCELERATION.md); they are not enabled in
the installed application. No DLPU speed-up or biometric accuracy result is
implied by the current build.

## Sources and licenses

- [AXIS ACAP documentation](https://developer.axis.com/acap/)
- [Device and SDK compatibility](https://developer.axis.com/acap/reference/axis-devices-and-compatibility/)
- [Official SDK examples](https://github.com/AxisCommunications/acap-native-sdk-examples)
- [OpenCV YuNet/SFace tutorial](https://docs.opencv.org/4.x/d0/dd4/tutorial_dnn_face.html)
- [OpenCV Zoo](https://github.com/opencv/opencv_zoo)
- [nlohmann/json](https://github.com/nlohmann/json)

Project code: [MIT](LICENSE). Models and dependencies: [third-party notices](NOTICE.md).
This application is independently developed and is not an AXIS product.
