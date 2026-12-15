# ARTPEC-9 detection in 0.4.0

For the 0.4.0 camera pipeline, see [CAMERA_PIPELINE.md](CAMERA_PIPELINE.md).
To reuse the exact signed 0.3.0 detector, see [DISTRIBUTION.md](DISTRIBUTION.md).
The following preparation and conversion procedure remains available for new candidates.

## Detector introduced in 0.3.0

Version 0.3.0 implements a Larod detector backend for **YuNet on the ARTPEC-9
DLPU**, followed by the existing **SFace CPU recognizer**. The gallery, enrolled
reference embeddings and identity rules keep their existing format.

**There is no representative-image DLPU model in the default CI package.** Auto
therefore reports CPU fallback until a validated candidate is packaged. Host
conversion, mocked Larod tests and successful SDK compilation do not establish
on-camera compiler acceptance, recognition accuracy, DLPU utilization or speedup.
The signed [0.2.4 release](https://github.com/Itamar-Shalev/axis-face-recognition-acap/releases/tag/v0.2.4)
is the user-confirmed CPU baseline on Q1728, P3288-LVE and Q6355-LE with AXIS OS
13.0.114. No DLPU measurement is inferred from that installation report.

## Development preparation and camera installation

Calibration prepares the numerical ranges of an already-trained detector for
integer inference. It does not enroll an identity, associate a name with a face,
or retrain the recognition gallery. The intended deployment is one calibrated,
validated detector packaged in the signed EAP for compatible ARTPEC-9 cameras.
Ordinary installation and adding people through the GUI do not require another
calibration run, model conversion, package build or signature.

The steps below are developer tools for preparing a **device-validation
candidate**. A completed collection from one person in one room is useful for
initial testing, but is not evidence that the candidate works across sites.
A distributable candidate needs representative people, distances, lighting,
poses and backgrounds, together with separate held-out scene checks. Each new
site still needs suitable camera placement, image quality and operating settings.

## Implemented runtime

| Component | Behavior |
| --- | --- |
| Backend | Request exactly `a9-dlpu-tflite`; reject an unexpected returned backend |
| Input | Fixed 640 × 384, NHWC BGR; preserve aspect ratio, top-left placement, zero padding; int8/uint8 contract quantization |
| Outputs | Explicit binding of all 12 YuNet heads by TFLite output port; dequantization, confidence, box/landmark decoding and NMS |
| Source mapping | Map coordinates back to the original image for existing SFace alignment and quality checks |
| Resources | One private Larod model; reusable mapped input/output tensors; validated shapes, element types, offsets and strides; DMA synchronization |
| Isolation | Separate executable worker, bounded IPC, five-minute model-load deadline and three-second job deadline |
| Readiness | Report DLPU active only after a real job and successfully validated/decoded outputs |
| Failure modes | Auto continues CPU detection; DLPU required pauses analysis; native preview and the API are independent |
| Status | Requested/active detector, CPU recognizer, model/hash, calibration, load time, latest job time and error reason |

The manifest requests the DLPU resource with `enabled: true, required: false` so
CPU fallback remains possible. This grants access; it does not convert models or
prove acceleration. `armnn-cpu-tflite` is a separate accelerated **CPU** backend
and is never labeled DLPU here. AXIS documents the supported route in
[ARTPEC-9 model conversion](https://developer.axis.com/computer-vision/on-device/system-on-chip/artpec-9/model-conversion/),
[accelerated CPU](https://developer.axis.com/computer-vision/on-device/system-on-chip/artpec-9/accelerated-cpu/)
and [manifest upgrades](https://developer.axis.com/acap/how-to-guides/upgrade-a-manifest/).

Larod has no public synchronous-job cancellation API used by this implementation.
The parent supervises the worker process and terminates ordinary userspace
stalls when a deadline expires. These deadlines are not a guarantee against an
unresponsive kernel or whole-device failure. After a failure, selecting CPU and
then Auto retries; the app does not continuously reload a rejected model.

Native encoded camera video remains independent of analytics. DLPU detection
reduces only the detector's work if the candidate runs efficiently; SFace,
preprocessing, tracking, image storage, events and competing camera apps still
contribute to total latency. No application FPS is promised from a model-job
microbenchmark.

## 1. Collect representative camera scenes privately

Use **100–200 distinct full-scene images**, normally 150. Include the intended
face sizes, positions, modest poses, lighting, empty scenes and multiple faces.
Distinct JPEG bytes alone do not prove that calibration covers those conditions.
Keep a separate held-out set for validation. The collector reads the existing
application API without changing settings, the gallery or camera configuration;
keep CPU or Auto analysis running during collection.

From the project folder in Windows PowerShell:

```powershell
py .\scripts\collect_calibration.py --camera https://CAMERA_ADDRESS --username CAMERA_ADMIN --output .\private\calibration-scenes --count 150
```

The password is prompted with `getpass`, is not a command-line argument and is
not saved. The output folder must be empty. Fresh full-frame JPEGs are saved
locally, duplicate images are skipped and an aggregate collection report is
written. The tool does not upload images or add them to GitHub.

The collector and measurement tool support both Basic and Digest authentication
over HTTPS, responding to the camera's authentication challenge. This includes
Basic-only cameras using the
[AXIS OS 13 default authentication policy](https://help.axis.com/en-us/axis-os-hardening-guide).
Use a local camera administrator account. A failed run can still leave a
`collection_report.json`, so choose a new output folder before retrying.

For a fresh folder on each Windows run:

```powershell
py .\scripts\collect_calibration.py --camera https://CAMERA_ADDRESS --username CAMERA_ADMIN --output ".\private\calibration-$(Get-Date -Format yyyyMMdd-HHmmss)" --count 150
```

TLS certificates are verified by default. For a camera certificate issued by a
private CA, add `--ca-file PATH_TO_CA.pem`. For an explicitly trusted laboratory
camera with a known self-signed certificate, `--insecure` is an opt-in exception;
use it only for that selected camera. The same trust options apply to measurement.
Do not place credentials in a URL, and keep these private images outside the
repository's published files.

## 2. Convert the pinned YuNet locally

### Windows: Docker Desktop launcher

Install and start [Docker Desktop](https://docs.docker.com/desktop/setup/install/windows-install/)
with its Linux container engine. From the project folder, use the existing host
Python to launch the isolated Linux Python 3.12 conversion environment:

```powershell
py .\scripts\prepare_dlpu.py
```

On Windows, the launcher looks for the Docker CLI in `PATH` first, then in the
standard Docker Desktop installation folders for all users and the current user.
An older PowerShell window can have a stale `PATH` even while Docker Desktop is
open. The fallback uses the existing `docker.exe` directly and includes its
directory in the Docker child process's `PATH` so credential helpers are also
available. It does not change the Windows environment. For a custom installation
outside those folders, reopen the terminal after installation or add that installation's `resources\bin`
directory to the terminal's `PATH`.

The launcher selects the most recently completed collector output under
`private/`, prints its path and checks the number of distinct images. Failed or
interrupted collections are not selected automatically. To select a specific
collection instead:

```powershell
py .\scripts\prepare_dlpu.py --calibration-dir .\private\calibration-20261212-020000
```

The date above is an example; use the actual directory printed by the collector
or shown under `private/`. The launcher does not install TensorFlow into the
Windows Python environment. It downloads the checksum-pinned public YuNet model
and prepares a cached container image from an explicit public-code allowlist.
The conversion container then runs with networking disabled, calibration images
and the source model mounted read-only, and a separate writable output directory.
Only a local Linux Docker engine is accepted. No calibration images, camera
credentials or identity gallery enter the image build context.

The launcher creates the conversion container, starts it, and polls its state
with separate bounded Docker calls. It does not attach the terminal or register
a Docker wait stream before starting the container. Progress messages identify
the current step and periodically confirm that conversion is still running;
the converter's final log is printed after it exits. A successful container exit
is followed by the existing model/report/contract checks before success is
reported.

If a Docker control call times out, the launcher reports the failed step and
the container identifier instead of waiting indefinitely. Failed or interrupted
containers are retained for diagnosis, and an interruption attempts a bounded
stop of only this conversion container. Successful containers are removed after
candidate validation. Existing photographs and output directories are preserved;
each retry uses a fresh candidate directory. A completed container build alone
does not establish that conversion has started or succeeded.

The first run downloads the Python container and pinned dependencies. Keep
Docker Desktop running. Successful conversion prints `DLPU candidate preparation
complete` and an exact output path under `private/dlpu-candidate/`. A new directory
is used for each run so a failed conversion cannot be mistaken for an earlier
successful candidate. The launcher validates the resulting model/report/contract
using the same checks as the package builder. Camera compilation, accuracy and
speed remain unverified at this point.

### Windows: native Python 3.12 alternative

If Docker Desktop can build the image but cannot start even a simple container,
the converter can also run directly in a separate Windows Python environment:

```powershell
py .\scripts\prepare_dlpu.py --native
```

This option needs **64-bit CPython 3.12** installed on the same computer. Check
with `py -3.12 --version`. Keep other Python installations; Python 3.14 cannot
host the pinned TensorFlow 2.19 conversion environment. An official Windows
installer is available on the
[Python 3.12.10 release page](https://www.python.org/downloads/release/python-31210/).
Choose **Windows installer (64-bit)**. If the Python launcher cannot find an
existing installation, pass its executable explicitly:

```powershell
py .\scripts\prepare_dlpu.py --native --python312 "C:\path\to\Python312\python.exe"
```

The launcher creates an isolated, reusable conversion environment under
`%LOCALAPPDATA%\AxisFaceLab` using the exact existing dependency versions in
`tools/artpec9/requirements.txt`. It installs those dependencies only in that
environment, calls its interpreter directly, and does not require activation or
a PowerShell execution-policy change. The first run downloads dependencies;
conversion then uses the existing local calibration folder and source model.
The converter performs no network operations or uploads, although native
execution does not provide Docker's operating-system network isolation.

Folder selection, duplicate checks, fresh output directories and final
model/report/contract validation are shared with the Docker path. It does not
collect another set of images or modify the existing gallery. Success still
means host preparation only; on-camera DLPU loading, accuracy and performance
must be measured separately. The optional Windows path is exercised in CI with
synthetic diagnostic inputs, which are rejected for packaging and never published.

This alternative replaces the **model conversion** step. The ACAP package build
below still uses Docker to build the SDK image, create a stopped container and
copy out the package; it does not start that container.

### Linux: existing conversion environment

The converter was exercised with Linux CPython 3.12. Use a separate environment;
TensorFlow is a development dependency, not software installed on the camera.

```bash
python3.12 -m venv .venv-artpec9
.venv-artpec9/bin/python -m pip install -r tools/artpec9/requirements.txt
python3 scripts/fetch_model.py --output-dir models
.venv-artpec9/bin/python tools/artpec9/prepare_models.py \
  --kind yunet \
  --model models/face_detection_yunet_2023mar.onnx \
  --calibration-dir private/calibration-scenes \
  --output private/dlpu-candidate/yunet
```

The script verifies the approved source hash, compares the translated float graph
with ONNX Runtime, calibrates int8 inference and executes the host interpreter.
Real calibration requires at least 100 distinct files. It preserves BGR channel
order and uses the same resize rounding and zero padding as the native pipeline.
AXIS's [quantization guidance](https://developer.axis.com/computer-vision/on-device/how-to-guides/pytorch-to-tflite/)
describes representative-image calibration; its size guidance is not an accuracy
certification.

The successful output directory contains:

| File | Purpose |
| --- | --- |
| `yunet_candidate_int8.tflite` | Quantized detector candidate |
| `yunet_candidate_report.json` | Source/candidate hashes, host parity, tensor semantics and calibration evidence |
| `yunet_runtime.json` | Versioned runtime contract: preprocessing, exact output ports, shapes, dtypes, scales and zero points |

The contract records `device_load_verified: false` and `accuracy_verified: false`.
Camera compilation and held-out accuracy remain separate gates. The runtime
checks the exact candidate hash and Larod metadata before using any tensors;
it never guesses same-shaped classification/objectness heads by their dimensions.

`--synthetic-calibration-smoke-only` remains available for conversion-tool testing.
Both normal runtime startup and the candidate packaging helper reject those
artifacts. Random calibration inputs are not suitable for deployed face analysis.

## 3. Build and sign a device-validation package

Keep the candidate and calibration data local. Build with Docker and the exact
vendor values for the signing account. If the Windows launcher created a dated
directory, substitute its exact printed output path for the example candidate
directory below:

```bash
python3 scripts/build.py \
  --vendor-id YOUR_VENDOR_ID \
  --vendor "Exact portal vendor name" \
  --dlpu-candidate-dir private/dlpu-candidate/yunet
```

The helper checks TFL3 format identification, bounded size, model SHA-256 and the
exact contract regenerated from the report. It copies only the candidate model
and runtime contract into the isolated build context. Calibration images,
identities, private directories and the conversion report are not packaged.
The target build links `liblarod`, as in the official
[VDO/Larod example](https://github.com/AxisCommunications/acap-native-sdk-examples/tree/main/vdo-larod).

Without `--dlpu-candidate-dir`, the normal local or GitHub Actions build contains
no calibrated detector. Such an EAP tests the integration and CPU fallback; it
is not an accelerated release. Do not upload calibration images to a public
workflow to change that limitation.

Install the resulting unsigned package only in the receiving camera's matching
Developer Mode context, or obtain a **new signature for that exact EAP** through
the official AXIS service before ordinary installation. Keep the established
app name and vendor identity for upgrades. The same signed EAP can be reused on
compatible cameras; settings and gallery edits do not need another signature.
See [distribution and signing](DISTRIBUTION.md).

## 4. Verify startup and compare CPU/DLPU measurements

Back up the existing gallery, update the app without uninstalling it, and reload
the GUI. Initially select **CPU** and confirm enrollment, settings, captured faces
and native video still work. Select **Auto · DLPU with CPU fallback** for the
candidate. The first model load may compile on the camera for several minutes.
Wait for **DLPU active** and verify the detector says `a9-dlpu-tflite`; the
recognizer should still say CPU. A resource grant, a loaded model or `Preparing
DLPU` is not successful inference.

Run separate measurements with comparable scenes and other applications enabled.
The helper only reads aggregate state and does not change the selected processor.

```powershell
py .\scripts\measure_acceleration.py --camera https://CAMERA_ADDRESS --username CAMERA_ADMIN --duration 120 --output .\private\cpu-measurement.json
```

After selecting the accelerated mode and waiting for readiness:

```powershell
py .\scripts\measure_acceleration.py --camera https://CAMERA_ADDRESS --username CAMERA_ADMIN --duration 120 --output .\private\dlpu-measurement.json --require-dlpu
```

`--require-dlpu` prevents a CPU/fallback run from passing as a DLPU measurement.
The report contains observed backend states, distinct analyzed-frame samples,
reported throughput, stage timings, fallback/restart/staleness findings and
aggregate errors. It is a sampled API observation, not capture of every analyzed
frame or a biometric accuracy test. Reports contain no face images, identities,
embeddings, credentials or camera address.

Repeat with zero, one and several visible faces. Record the camera model, OS,
EAP checksum, model hash and other active analytics. Check camera CPU/memory and
recording behavior separately. Distinguish:

- **Model load time:** preparation/compilation, separate from steady inference.
- **DLPU job time:** the model job in the worker.
- **Detector time:** resize, quantization, transport, job and postprocessing.
- **Whole analysis time/FPS:** also includes SFace, quality, tracking and storage.

Compare detections and five landmarks against the CPU baseline on held-out
scenes. Test close/far faces, lighting, pose, motion and several people; record
missed detections, wrong detections, missed identity matches and wrong identity
matches separately. Keeping SFace unchanged preserves the embedding contract but
different detector landmarks can still affect alignment and recognition scores.
Check events, profile uploads, reboot persistence and sustained resource use.

If compilation fails, preserve the App log's fixed failure reason and the model
hash. Do not switch to a CPU Larod device and count it as DLPU success. The GUI
and CPU path provide a recovery route. See
[AXIS model testing](https://developer.axis.com/computer-vision/on-device/test-your-model/)
and [the project validation record](VALIDATION.md).

## Historical conversion evidence from the 0.2.4 development cycle

The earlier optional tool translated both pinned models, calibrated with eight
synthetic inputs and executed the host int8 interpreter. Those artifacts were
not shipped in 0.2.4 and are not production candidates for 0.3.0.

| Historical host check | YuNet | SFace |
| --- | ---: | ---: |
| Candidate input, NHWC | 1 × 384 × 640 × 3 | 1 × 112 × 112 × 3 |
| Candidate bytes | 124,768 | 9,966,792 |
| Largest absolute float translation difference | 0.000005842 | 0.000002087 |
| Largest normalized maximum float difference | 0.000023018 | 0.000002028 |
| Unquantized float tensors | 0 | 0 |
| Host int8 inference | Passed | Passed |
| ARTPEC-9 compilation / face accuracy | Not tested | Not tested |

Float comparison used three deterministic synthetic inputs; it checks graph
translation, not identification accuracy. Exact hashes, package versions and
operator counts are retained in
[`host_smoke_report.json`](../tools/artpec9/host_smoke_report.json). The new
runtime-contract exporter was also exercised by rerunning the YuNet host smoke
conversion; its output remains explicitly diagnostic-only.

SFace conversion remains an experiment, outside the 0.3.0 runtime. Its learned
per-channel PReLU slopes, alignment, normalization and flattened weight ordering
must be preserved. A future accelerated recognizer requires separate validation
of score distributions and gallery compatibility; do not mix old/new embedding
formats merely because both have 128 components.

## Standalone diagnostic and primary references

`tools/larod_probe.c` remains a separate diagnostic. It can enumerate Larod devices
or benchmark an explicitly selected model with zero input tensors. Its output
cannot establish face accuracy or full application FPS. Use only an authorized
ACAP execution context with the DLPU resource grant:

```bash
$CC -std=c11 -O2 -Wall -Wextra -Werror tools/larod_probe.c \
  $LDFLAGS $(pkg-config --cflags --libs liblarod) -o larod_probe
./larod_probe
./larod_probe a9-dlpu-tflite PATH_TO_CANDIDATE.tflite 30
```

The runtime integration follows the public
[Larod API](https://developer.axis.com/acap/api/src/api/larod/html/larod_8h.html)
and [VDO/Larod guide](https://developer.axis.com/acap/how-to-guides/computer-vision-on-device/).
The quantized graph must satisfy the ARTPEC-9
[supported operations](https://developer.axis.com/computer-vision/on-device/system-on-chip/artpec-9/supported-ops/)
and [optimization constraints](https://developer.axis.com/computer-vision/on-device/system-on-chip/artpec-9/optimization-tips/).
Matching operator names alone does not prove camera compiler acceptance.
YuNet decoding is checked against the pinned
[OpenCV implementation](https://github.com/opencv/opencv/blob/0654a42e19215ef25b1d367d822f3c630447e7c7/modules/objdetect/src/face_detect.cpp).
