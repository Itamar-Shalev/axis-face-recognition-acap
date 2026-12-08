# Validation status

This document separates implemented source from validated execution.

| Layer | Status |
| --- | --- |
| Python syntax and portable enrollment/build tests | Passed: 16 tests, including OpenCV JSON interoperability |
| Portable C++ configuration, geometry and identity-decision tests | Both suites compiled with warnings as errors and passed |
| Model file size and SHA-256 verification | Both public model files verified locally |
| OpenCV JSON gallery interoperability | Checked using OpenCV 4.14 |
| Model inference on a development computer | YuNet detection, SFace embedding, and local enrollment passed using an upstream sample image |
| ACAP SDK 13 target compilation | Passed: aarch64 compilation, linking, manifest validation and EAP packaging in GitHub Actions |
| EAP installation on AXIS Q1728 / OS 13.0.114 | Pending camera access |
| On-camera recognition and sustained performance | Pending camera test |

Portable tests do not validate target compilation or camera behavior. The SDK
build has now passed; VDO behavior, camera graphics, runtime library loading,
dynamic-user permissions and sustained inference performance still require an
actual camera test.

Development-computer inference was exercised with OpenCV 4.14.0 and the exact
checksum-pinned public models. The test used OpenCV's public sample image,
assigned a neutral fixture label, and kept the image and generated template
outside the repository. This checks that the inference/enrollment pipeline
executes; it is not a face-recognition accuracy evaluation.

Observed host smoke-test output: one detected face, a 128-component embedding,
cosine similarity 1.0 against the same reference, and no detections in a blank
image. Self-matching checks pipeline consistency only.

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

Installation and execution on the camera remain unverified.

## First camera test

Record the date, Git commit, EAP checksum and exact camera firmware before testing.

1. Confirm the unsigned EAP installs with the camera's Developer Mode vendor ID.
2. Start with no gallery. Confirm blue face boxes and the explicit detection-only log.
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

## Results to fill after hardware testing

| Measurement | Result |
| --- | --- |
| Date / commit | Pending |
| Camera / firmware | AXIS Q1728 / 13.0.114 (user-reported target) |
| EAP SHA-256 | `189c7f15c4b0ffdeccb660671dd4b17def1dc4fa22598f17449a84da99d8cb07` |
| SDK build | Passed: manual run 48088011640, commit `1a9ed0d25ba93a56c62211edf4e8749817ff28db` |
| Installation | Pending |
| Detection / recognition | Pending |
| One-face processed FPS | Pending measurement |
| Five-face processed FPS | Pending measurement |
| CPU / memory / other apps | Pending measurement |
| Shutdown / restart | Pending |

## How to report a problem

Include the error text, camera model, OS, commit and whether the issue occurs
during build, installation, startup, enrollment or inference. Remove camera
addresses, credentials, OAK values, personal names and biometric galleries from
public issue attachments. A reproduction should use synthetic data where possible.
