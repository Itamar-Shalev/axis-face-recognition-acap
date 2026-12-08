# Face Recognition Lab for AXIS ACAP

**A native C++ learning project for detecting faces and recognizing locally enrolled people on an AXIS camera.**

By [Itamar Shalev](https://github.com/Itamar-Shalev).

| Target | Implementation |
| --- | --- |
| Camera | AXIS Q1728 |
| AXIS OS | 13.0.114 |
| Processor / build architecture | ARTPEC-9 / `aarch64` |
| SDK | ACAP Native SDK 13.0.0 |
| Models | OpenCV YuNet + SFace |
| Execution | On-camera CPU, one OpenCV thread |
| Package | `face_recognition`, version 0.1.0 |
| Status | Experimental; camera detection and boxes confirmed, identity validation pending |

This version deliberately uses OpenCV's CPU backend. The camera has a DLPU, but
these ONNX models have **not** been converted or validated for that accelerator.
Requested capture FPS is not a performance guarantee.

## What it does

- Captures RGB frames from the camera through VDO, requesting 640 × 360 at 3 FPS.
- Detects faces and landmarks with YuNet.
- Aligns each selected face, extracts an SFace embedding, and compares it with a
  private gallery of enrolled people.
- Returns a name only if the best identity passes a cosine threshold and is
  sufficiently separated from the next identity; otherwise returns `Unknown`.
- Draws face boxes on the camera stream and reports names and scores in **App log**.
- Supports private enrollment on your computer and a separate SSH gallery upload.
- Handles termination, video-buffer cleanup, gallery reloads, and bounded work per frame.

**Video shows colored boxes. Names appear in App log in this first version.**

| Box | Meaning |
| --- | --- |
| Green | An enrolled identity passed the matching decision |
| Orange | Face evaluated; identity is `Unknown` |
| Blue | Identification was not evaluated: no gallery or the per-frame limit was reached |

Up to five faces are evaluated for identity per frame, largest first. Up to 32
boxes are drawn. Face numbers in logs are frame positions, **not persistent track IDs**.

## Architecture

```mermaid
flowchart TD
    P["Reference photos on your computer"] --> E["Local enrollment: YuNet + SFace"]
    E --> G["Private gallery.json"]
    G --> U["SSH upload to camera localdata"]
    V["Camera RGB frames through VDO"] --> D["YuNet face detection"]
    D --> A["Face alignment and SFace embedding"]
    A --> M["Compare enrolled identities"]
    U --> M
    M --> B["Colored video boxes"]
    M --> L["Names or Unknown in App log"]
```

Models are downloaded on the build/enrollment computer. Inference and matching
run inside the camera. The application does not upload frames to a cloud service
or save face photographs. Enrollment galleries are biometric templates and stay
outside this public repository.

## Start here

The complete beginner walkthrough is in [Windows setup](docs/SETUP_WINDOWS.md).

1. Install Git, Python 3.10 or newer, and Docker Desktop using Linux containers.
2. Enable **Developer Mode** on your camera and obtain its case-sensitive `vendorId`.
3. Clone this repository and build an unsigned development package:

   ```powershell
   git clone https://github.com/Itamar-Shalev/axis-face-recognition-acap.git
   cd axis-face-recognition-acap
   py scripts/build.py --vendor-id YOUR_VENDOR_ID
   ```

4. Install the `.eap` from `dist/` using the camera's **Apps → Add app**, then start it.
5. Enroll yourself locally, upload the resulting gallery, and restart the app.

Without a gallery, the app detects faces and clearly logs that identification is
not enrolled. A gallery is never included in the EAP or a GitHub Actions artifact.

### Enroll a person

Create a folder such as `private/photos/itamar/` containing clear reference photos
of that person. Each image must contain exactly one detectable face. The
`private/` directory and common image formats are ignored by Git.

```powershell
py -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r requirements-enroll.txt
.\.venv\Scripts\python.exe scripts/enroll.py --name "Itamar" --images private/photos/itamar
```

The script verifies the public models and writes `private/gallery.json`. It stores
normalized embeddings and display names, not copies of your reference photos.
Run the same command with another name and image folder to add another person.
Use `--replace` to replace a named person's existing reference templates.

Enrollment detects faces on an aspect-preserving image with a longest edge of
at most 640 pixels. It maps the detected box and landmarks back to a larger
image for SFace alignment. This handles close-up reference photos without
lowering the detection threshold; every photo must still contain exactly one
detected face. See [Windows setup](docs/SETUP_WINDOWS.md#5-enroll-yourself).

### Upload the gallery

In the camera, enable SSH access for the Developer Mode application account
`acap-face_recognition` and set its password. Then run locally:

```powershell
py scripts/deploy_gallery.py --host CAMERA_IP --gallery private/gallery.json
```

OpenSSH handles host-key verification and the password prompt. The script uses
SSH standard input, so an SFTP server is not required. It atomically replaces the
gallery under `/usr/local/packages/face_recognition/localdata/`. Restart the app
from **Apps**, then inspect **App log**.

No password is placed in the command, repository, or build configuration.

## Build through GitHub Actions

The **Check and build ACAP** workflow runs portable checks and an SDK target
compile on pushes and pull requests. The automatic compile uses a synthetic
vendor ID and discards its package. To build a package for your camera:

1. Open **Actions → Check and build ACAP → Run workflow**.
2. Enter your Developer Mode `vendorId`, or define the repository variable
   `ACAP_VENDOR_ID` first.
3. Download the `face-recognition-acap-aarch64` artifact after a successful run.
4. Unzip it and install the `.eap` on your matching Developer Mode camera.

The artifact contains the development EAP, license text and `SHA256SUMS`.
It does not contain camera addresses, OAK values, passwords, photos or galleries.
The vendor ID is embedded in the package manifest as required by Axis; only enter
the vendor ID here, **never the camera's OAK**.

For pushes and pull requests, check **Verify aarch64 cross-compilation** separately
from portable tests. For a manual build, check **Build unsigned aarch64 EAP** and
its uploaded artifact.

## Configuration

Version 0.1 uses command-line options recorded in the manifest's `runOptions`.
These are development settings; there is no app settings page yet. Change the
options and rebuild, or run the binary as the app's SSH user for debugging.

| Option | Default | Meaning |
| --- | --- | --- |
| `--fps` | 3 | Requested capture rate, range 1–15 |
| `--score` | 0.8 | Face detector score threshold |
| `--nms` | 0.3 | Face-box overlap suppression threshold |
| `--top-k` | 500 | Detector candidate limit |
| `--max-faces` | 5 | Maximum identity evaluations per frame |
| `--match-threshold` | 0.5 | Minimum cosine similarity for a name |
| `--gallery` | `localdata/gallery.json` | Private reference gallery |
| `--no-recognition` | off | Detection-only diagnostic mode |

The matching ambiguity margin is currently 0.05. For multiple people, the best
identity must exceed the next **different identity** by at least this amount.
Multiple photos of one person are combined using that person's best template.

These thresholds are initial lab settings, not calibrated guarantees. Evaluate
known and unregistered people under your camera's lighting and viewpoint.
There is no liveness/anti-spoofing feature, persistent person tracking, or access
control decision logic in this project.

## Validation and limitations

See [validation status and the camera checklist](docs/VALIDATION.md).

The first [SDK aarch64 build passed](https://github.com/Itamar-Shalev/axis-face-recognition-acap/actions/runs/47715419141),
including compilation, linking, manifest validation and EAP packaging. That
automatic check used a synthetic vendor ID and discarded its package.

A subsequent [manual development-package build passed](https://github.com/Itamar-Shalev/axis-face-recognition-acap/actions/runs/48088011640)
for commit `1a9ed0d25ba93a56c62211edf4e8749817ff28db`, using the vendor ID from
the camera's installed Developer Mode app. The EAP and its checksum are recorded
in [validation status](docs/VALIDATION.md).

On 2026-12-08, user-provided camera screenshots and an approximately one-minute
App log excerpt confirmed installation, startup, face detection and blue video
boxes on the Q1728. With an empty enrollment gallery, the log reported about
3 processed FPS at 640 × 360 on the CPU. This was a detection-only smoke test;
named identification, recognition performance and sustained operation still
require validation. No biometric accuracy claim is made.

Portable checks:

```bash
python3 -m unittest discover -s tests -p 'test_*.py' -v
g++ -std=c++17 -Wall -Wextra -Werror -Iapp tests/test_detection_utils.cpp -o /tmp/test_detection_utils
/tmp/test_detection_utils
g++ -std=c++17 -Wall -Wextra -Werror -Iapp tests/test_identity_decision.cpp -o /tmp/test_identity_decision
/tmp/test_identity_decision
```

An additional JSON interoperability check runs when OpenCV is installed. This
checks the gallery format used by the native OpenCV reader without requiring
private photos or a camera.

## Repository guide

| Path | Purpose |
| --- | --- |
| `app/face_detection.cpp` | VDO capture, inference loop, boxes, logs, cleanup |
| `app/recognition.cpp` | Gallery validation, SFace extraction and matching |
| `app/identity_decision.hpp` | Tested identity threshold and ambiguity decisions |
| `app/detection_utils.hpp` | Tested arguments and box geometry |
| `app/manifest.json` | SDK 13 application metadata and declared permissions |
| `scripts/build.py` | Isolated Docker build, artifact extraction and checksums |
| `scripts/fetch_model.py` | Public-model download and SHA-256 verification |
| `scripts/enroll.py` | Local photo enrollment into a private gallery |
| `scripts/deploy_gallery.py` | Private gallery upload through OpenSSH |
| `.github/workflows/build.yml` | Portable checks, automatic target compilation, manual EAP build |
| `docs/` | Setup, validation and development notes |

## Roadmap

- Enroll a person and validate named identification on the Q1728, then complete the remaining camera tests.
- Add a live app interface with face names and enrollment management.
- Add camera events or MQTT integration after stable identification is established.
- Evaluate DLPU-compatible models and the complete conversion pipeline.
- Add tracking and identity smoothing based on measured behavior.

## Sources and acknowledgments

- [Axis ACAP documentation](https://developer.axis.com/acap/)
- [SDK and AXIS OS compatibility](https://developer.axis.com/acap/reference/axis-devices-and-compatibility/)
- [Developer Mode](https://developer.axis.com/acap/get-started/set-up-developer-environment/set-up-device-advanced/#developer-mode)
- [Axis Native SDK examples](https://github.com/AxisCommunications/acap-native-sdk-examples)
- [OpenCV face detection and recognition](https://docs.opencv.org/4.x/d0/dd4/tutorial_dnn_face.html)
- [OpenCV Zoo models](https://github.com/opencv/opencv_zoo)

Project code: [MIT license](LICENSE). Model and dependency terms:
[third-party notices](NOTICE.md). This is an independent personal learning project.
