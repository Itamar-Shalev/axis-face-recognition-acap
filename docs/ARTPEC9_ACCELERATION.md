# ARTPEC-9 acceleration: implementation evidence and remaining device work

## Current release and what was actually tested

The application's current inference backend is **OpenCV DNN on the CPU**. Smooth
camera playback and faster analysis scheduling do not turn those calls into DLPU
inference. The default EAP still uses the checksum-pinned YuNet and SFace ONNX
models. It contains neither the experimental TFLite candidates nor an enabled
Larod inference path.

This repository now includes a working, optional model-preparation experiment and
a standalone Larod diagnostic. They are outside the normal build and enrollment
requirements. Both pinned models were translated, quantized to int8, and executed
with the host TFLite interpreter. The translated floating-point graph was checked
against the original ONNX model with ONNX Runtime.

| Host check | YuNet detector | SFace recognizer |
| --- | ---: | ---: |
| Candidate input, NHWC | 1 × 384 × 640 × 3 | 1 × 112 × 112 × 3 |
| Candidate bytes | 124,768 | 9,966,792 |
| Largest absolute float translation difference | 0.000005842 | 0.000002087 |
| Largest normalized maximum float difference | 0.000023018 | 0.000002028 |
| Unquantized float tensors in candidate | 0 | 0 |
| Host int8 inference completed | Yes | Yes |
| Actual ARTPEC-9 model compilation completed | **Not tested** | **Not tested** |
| Face accuracy after quantization established | **Not tested** | **Not tested** |

The float comparison used three deterministic synthetic inputs. The normalized
maximum difference is the largest absolute difference divided by the largest
absolute reference output, assessed separately for each output. It is not a face
recognition accuracy score. Eight synthetic inputs calibrated the smoke artifacts
solely to exercise the conversion toolchain. These artifacts must **not** be used
for recognition, enrollment, or a production EAP.

Exact source/candidate hashes, output tensor semantics, quantization scales,
operator counts, package versions and test flags are recorded in
[`tools/artpec9/host_smoke_report.json`](../tools/artpec9/host_smoke_report.json).
The binary smoke artifacts are deliberately outside the repository and default
release package.

## The supported hardware route

AXIS documents ARTPEC-9 inference through Larod's `a9-dlpu-tflite` device using
int8/uint8 TFLite models. The model is compiled on the camera when it is loaded;
the service caches compiled models. An x86 conversion job cannot establish that
the camera compiler will accept a particular graph. The first load can take
minutes. See [ARTPEC-9 model conversion](https://developer.axis.com/computer-vision/on-device/system-on-chip/artpec-9/model-conversion/)
and [Larod inference backends](https://www.developer.axis.com/acap/acap-native-sdk-version-12/api/src/api/larod/html/md__opt_builder-doc_larod_doc_nn-inference.html).

`armnn-cpu-tflite` is a separate accelerated **CPU** backend; it is not a DLPU
fallback that can truthfully be labelled DLPU. AXIS describes it in
[Accelerated CPU](https://developer.axis.com/computer-vision/on-device/system-on-chip/artpec-9/accelerated-cpu/).

On AXIS OS 13, an ACAP that uses the DLPU must also request the resource in its
manifest. For a separate validation application that requires the DLPU:

```json
{
  "resources": {
    "deepLearningProcessor": {
      "enabled": true,
      "required": true
    }
  }
}
```

This is a resource declaration inside a complete ACAP manifest, not an executable
configuration file. It does not convert models or enable acceleration by itself.
The current CPU application's manifest does not grant this DLPU resource. See
[Upgrade a manifest](https://developer.axis.com/acap/how-to-guides/upgrade-a-manifest/).

## Why direct ONNX loading is insufficient

The exact detector contains 53 convolutions, 15 ReLUs, four max pools, two nearest
neighbor resizes and 12 output heads. The conversion keeps the detector's head
meanings and uses 640 × 384 input: the existing 640 × 360 analysis view needs
bottom padding to the detector's multiple of 32. Decoding must retain stride
8/16/32, box transformations, five landmark positions and the same NMS policy.

The exact SFace model contains 27 channel-specific PReLUs, with learned slopes
that include negative values and values above one. Replacing them with a single
LeakyReLU changes the network. The optional converter instead preserves each
learned slope using the identity:

```text
PReLU(x, alpha) = ReLU(x) + (-alpha) * ReLU(-x)
```

It moves the input normalization `(pixel - 127.5) / 128` into preprocessing,
folds the affine transform before the fully connected layer into its weights,
and preserves the original flatten order by reordering those weights. It also
restores explicit 1 × 1 × 1 × C multiplication constants after TFLite's scalar
folding. The latter rewrite is checked for exactly equal host int8 output.

The resulting operator inventory matches names in the published ARTPEC-9
operator families, but this alone does not prove compiler acceptance: per-layer
padding, tensor layout, scale constraints and memory requirements still apply.
See [supported operations](https://developer.axis.com/computer-vision/on-device/system-on-chip/artpec-9/supported-ops/)
and [optimization constraints](https://developer.axis.com/computer-vision/on-device/system-on-chip/artpec-9/optimization-tips/).

## Reproduce model preparation locally

The optional tool was exercised with Linux CPython 3.12. Install it into its own
environment; these packages are not required on the camera or by ordinary users
installing an EAP:

```bash
python3.12 -m venv .venv-artpec9
.venv-artpec9/bin/python -m pip install -r tools/artpec9/requirements.txt
python3 scripts/fetch_model.py --output-dir models
```

For a public-model, synthetic-data toolchain check:

```bash
.venv-artpec9/bin/python tools/artpec9/prepare_models.py \
  --kind yunet \
  --model models/face_detection_yunet_2023mar.onnx \
  --output private/dlpu-smoke/yunet \
  --synthetic-calibration-smoke-only

.venv-artpec9/bin/python tools/artpec9/prepare_models.py \
  --kind sface \
  --model models/face_recognition_sface_2021dec.onnx \
  --output private/dlpu-smoke/sface \
  --synthetic-calibration-smoke-only
```

Each command writes a candidate `.tflite` and a JSON report only after the host
checks pass. The report retains `device_load_verified: false`,
`recognition_accuracy_verified: false`, and `use_for_enrollment: false`. Successful
conversion is not a release gate for accuracy or an assertion of device support.

The same commands can run as an optional GitHub Actions job with only the public
model files and synthetic data. They do not require an AXIS proprietary desktop
compiler, camera credentials or personal images. Keep that job separate from the
ordinary ACAP build. Actual device compilation and on-camera measurements require
the camera or a deliberately configured hardware runner.

### Calibration with real local data

For an accuracy candidate, replace the synthetic flag with `--calibration-dir`.
The tool makes no network requests and does not upload images. Supply at least
100 varied local examples for each model; the AXIS conversion guide suggests
roughly 100–200 representative images, with coverage of the deployment's lighting
and appearance conditions. See [AXIS quantization guidance](https://developer.axis.com/computer-vision/on-device/how-to-guides/pytorch-to-tflite/).

| Model | Required local input | Tool preprocessing |
| --- | --- | --- |
| YuNet | Camera scene images, including expected face sizes and backgrounds | BGR, preserve aspect ratio, fit within 640 × 384, pad bottom/right with zero |
| SFace | **Aligned** 112 × 112 face crops produced with the same five landmark transform as enrollment | BGR file to RGB, normalize `(pixel - 127.5) / 128`, quantize using the exported input scale |

Resizing an arbitrary portrait to 112 × 112 does not reproduce SFace alignment.
Generate aligned calibration crops locally with `FaceRecognizerSF.alignCrop`
using the five YuNet landmarks, as done by the existing enrollment path. Keep
calibration inputs outside Git and use a different set of images for validation.
The upstream [OpenCV alignment and feature implementation](https://github.com/opencv/opencv/blob/0654a42e19215ef25b1d367d822f3c630447e7c7/modules/objdetect/src/face_recognize.cpp)
defines the preprocessing contract used by this project.

Example once those folders exist:

```bash
.venv-artpec9/bin/python tools/artpec9/prepare_models.py \
  --kind yunet --model models/face_detection_yunet_2023mar.onnx \
  --calibration-dir private/calibration-scenes \
  --output private/dlpu-candidate/yunet

.venv-artpec9/bin/python tools/artpec9/prepare_models.py \
  --kind sface --model models/face_recognition_sface_2021dec.onnx \
  --calibration-dir private/calibration-aligned-faces \
  --output private/dlpu-candidate/sface
```

These are still candidates. Neither 100 images nor an int8 file establishes the
recognition operating point. The script deliberately leaves accuracy unverified.

## Compile and use the separate camera diagnostic

[`tools/larod_probe.c`](../tools/larod_probe.c) uses the public Larod C API and
libc. It has no connection to the active face gallery and never reads photographs.
Build inside the SDK after sourcing its environment:

```bash
$CC -std=c11 -O2 -Wall -Wextra -Werror \
  tools/larod_probe.c $LDFLAGS \
  $(pkg-config --cflags --libs liblarod) -o larod_probe
```

The SDK pkg-config package is named `liblarod`, as in the official
[vdo-larod Makefile](https://github.com/AxisCommunications/acap-native-sdk-examples/blob/main/vdo-larod/app/Makefile).
Keep the SDK's `LDFLAGS` when linking the target binary.

The source was syntax-checked against AXIS's published Larod 3.6.81 header. The
SDK build is the target linkage check; this host check is not a camera run. API
reference: [Larod header](https://developer.axis.com/acap/api/src/api/larod/html/larod_8h.html).

**Run the binary only in an authorized diagnostic ACAP context that declares the
DLPU resource.** The existing CPU application's SSH user does not gain that
permission merely because a probe executable has been copied into its directory.
An access-denied result from that context would not establish that the hardware
is missing. This document does not prescribe a permissions bypass or a firmware
change. A separate diagnostic ACAP must use the vendor/device signing or
Developer Mode procedure applicable to that camera.

Within that diagnostic context, enumeration is the default:

```bash
./larod_probe
```

Load/benchmark an explicitly chosen candidate:

```bash
./larod_probe a9-dlpu-tflite localdata/yunet_candidate_int8.tflite 30
./larod_probe a9-dlpu-tflite localdata/sface_candidate_int8.tflite 30
```

The probe loads a private model, requests the exact named backend, refuses an
unexpected backend, allocates/tracks reusable tensors, initializes synthetic
input, runs three warmups, and reports 30 measured jobs. It includes load time,
mean/median/p95 job latency, active backend and tensor metadata. Models and tensors
are released when the session ends. The sample input is zero tensors; output
explicitly says that recognition accuracy and full-application FPS were not
measured. CPU preparation, video capture, tracking, storage and event delivery
are outside this microbenchmark.

Keep the complete failure message if device compilation rejects a candidate.
Do not change the requested backend to CPU and count that as DLPU success. AXIS's
[model testing guide](https://developer.axis.com/computer-vision/on-device/test-your-model/)
describes `larod-client` and Larod service logs as complementary tools.

## Integrating a proven candidate

The first useful hardware milestone is a **YuNet-on-DLPU / SFace-on-CPU** pipeline.
That can reduce detector cost while keeping the existing recognition embedding
model and gallery contract. It still requires verified input preprocessing,
quantized output dequantization, head decoding, landmark mapping and device
measurements. It is not implemented in the current EAP.

The full path then adds the validated SFace candidate through Larod. The app must
load models once, reuse mapped tensors, expose startup/compilation progress and
report the actual active backend separately for detection and recognition.
Camera preview should continue using the encoded camera stream independently of
analysis completion. AXIS's [VDO/Larod integration guide](https://developer.axis.com/acap/how-to-guides/computer-vision-on-device/)
and [vdo-larod example](https://github.com/AxisCommunications/acap-native-sdk-examples/tree/main/vdo-larod)
show the supported APIs for those components.

Before accepting a quantized recognizer, measure held-out same-person and
different-person score distributions, including distance, pose, lighting,
occlusions and multiple concurrent faces. Quantization can change score margins
even if output dimension remains 128. Record model hash, preprocessing version,
quantization parameters and gallery compatibility. Keep old registered references;
regenerate compatible embeddings from retained aligned images when available, or
require explicit re-enrollment. Do not silently compare arbitrary old/new
embedding formats or delete people during migration.

Finally measure the application on the target camera with its normal other apps
running: zero/one/multiple faces, capture and recognition latency, dropped or
stale frames, sustained CPU/memory use and event delivery. Neither another model's
advertised DLPU speed nor this host conversion result gives a defensible FPS
promise for this face pipeline.
