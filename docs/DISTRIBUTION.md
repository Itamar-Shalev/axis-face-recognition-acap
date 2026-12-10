# Installing on another ARTPEC-9 camera

The application package contains program code, GUI assets, public model files
and licenses. It must not contain enrolled identities, reference photographs,
captured faces, webhook tokens, camera addresses or device ownership keys.
Each new camera starts with its own settings and gallery; enroll through its GUI
or deliberately import a private gallery backup.

The signed [0.2.4 release](https://github.com/Itamar-Shalev/axis-face-recognition-acap/releases/tag/v0.2.4)
is the user-confirmed CPU baseline on Q1728, P3288-LVE and Q6355-LE with OS
13.0.114. Version 0.3.0 is a DLPU development branch: its default package contains
no calibrated accelerated detector and runs the CPU fallback. A new candidate
must complete its own hardware acceptance; signing does not change that status.

## Two installation paths

| Package | Required on the receiving camera | Intended use |
| --- | --- | --- |
| Unsigned development EAP | Developer Mode for that camera and a matching `vendorId` | Development and hardware testing. |
| AXIS-signed EAP | Compatible hardware and AXIS OS | Ordinary application installation without device-specific Developer Mode. |

AXIS OS 13 requires signed application packages for normal installation. AXIS
provides a signing route for developers outside the TIP programme as well as the
TIP Service Portal. Signing identifies the software provider and protects
package integrity; it does not validate this application's recognition accuracy.
Source: [ACAP 13 application signing](https://developer.axis.com/acap/how-to-guides/service-portal/acap-application-signing/).

## Develop on a second camera

Obtain and install Developer Mode for the **receiving** camera through the
[official AXIS Developer Mode page](https://www.axis.com/support/acap-developer-mode).
Its Developer Mode package is tied to a device and vendor, and is not transferred
from the first camera. Read its displayed `vendorId`. An unsigned build must
match that value exactly; do not assume values from unrelated accounts match.

The build helper accepts the development identifier without editing the tracked
manifest placeholder:

```powershell
py .\scripts\build.py --vendor-id YOUR_ACTUAL_VENDOR_ID
```

Use a real value in place of the text above. The identifier is required for the
build; camera OAK and administrator password are not build inputs.

Uninstalling Developer Mode removes unsigned applications and their associated
application SSH users. Back up the private gallery before a transition that
removes the installed app. See [AXIS Developer Mode documentation](https://developer.axis.com/acap/get-started/set-up-developer-environment/set-up-device-advanced/).

## Sign a package for ordinary distribution

For a non-TIP account:

1. Open the official [ACAP Signing Service](https://www.axis.com/support/acap-signing)
   and sign in with your AXIS account.
2. Review the terms and account-specific manifest information.
3. Build with `--vendor "Exact portal vendor name"` and the supplied `--vendor-id`.
   Preserve case. The helper injects those account-specific values without
   editing the tracked manifest. This project uses manifest schema 2.x.
4. Rebuild the EAP with those values, then upload the resulting file to the service.
5. Download the signed result and retain it as a separate release artifact.

TIP partners use their registered application's information in the ACAP Service
Portal, including the portal's applicable `appId`, `vendor` and `vendorId` fields.
Follow the current [official signing instructions](https://developer.axis.com/acap/how-to-guides/service-portal/acap-application-signing/).

The build helper injects `vendorId` and the optional exact `--vendor` name; it
neither obtains account values nor signs packages. The GitHub Actions manual run
also accepts both values. A successful unsigned CI build is not a signed
release, and a public GitHub repository does not make an EAP installable on a
normal AXIS OS 13 camera.

Calculate the checksum of the **signed file** after downloading it, then publish
that checksum alongside the signed release. Retain source version, SDK version,
model checksums and validation results with the release so the binary's origin
and tested compatibility can be traced.

### Which changes require signing again?

Sign **each newly built or changed EAP** intended for normal AXIS OS 13
installation. Adding a calibrated model, changing code or rebuilding a release
creates a new package; its previous signature cannot be transferred. The same
unchanged signed EAP can be installed on compatible cameras without signing it
again for every device. Editing settings, people, groups or the private gallery
at runtime does not change the package and requires no new signature.

Keep the established application name and vendor identity when producing an
upgrade. Use the AXIS account whose vendor information matches the manifest;
another email/account may have a different vendor identity. GitHub can build and
publish artifacts, but this project has no automated signing integration with
the AXIS service. Development iterations can use appropriately authorized
Developer Mode cameras until the final EAP is ready for signing.

## Building a DLPU candidate package

Follow [the local calibration workflow](ARTPEC9_ACCELERATION.md), then build:

```bash
python3 scripts/build.py --vendor-id YOUR_VENDOR_ID --vendor "Exact portal vendor name" \
  --dlpu-candidate-dir private/dlpu-candidate/yunet
```

Only `yunet_int8.tflite` and its versioned `yunet_runtime.json` enter the package.
The build verifies size, SHA-256, report/contract consistency and real calibration;
it rejects diagnostic synthetic candidates. It never recursively copies that
directory or calibration images. The ordinary GitHub Actions package job has no
such candidate and must not be published as a measured DLPU release.

## Compatibility is more than the processor name

ARTPEC-9 uses `aarch64`, but an installable application also needs the target
device's runtime APIs and suitable AXIS OS version. AXIS documents hardware and
software compatibility separately in its
[device compatibility reference](https://developer.axis.com/acap/reference/axis-devices-and-compatibility/).

This build targets ACAP Native SDK 13 and AXIS OS **13.0.114 or later within major
version 13**, as declared by its manifest. It uses the camera's video capture,
overlay, AXIS Event, HTTP and networking facilities. Version 0.3.0 also links
Larod and requests the optional DLPU resource. A compatible packaged TFLite
candidate can run YuNet on `a9-dlpu-tflite`; SFace remains on the CPU. The presence
of ARTPEC-9 hardware or the resource declaration alone does not activate that path.

The same correctly signed `aarch64` EAP is the intended distribution artifact
for compatible ARTPEC-9 cameras. Do not advertise every ARTPEC-9 model as validated
until this application has been installed and checked on those models. Capture
modes, rotation, concurrent analytics, memory and storage conditions can differ.

### Receiving-camera acceptance check

Install through **Apps > Add app**, start Face Recognition Lab and click **Open**.
Verify the GUI can obtain current frames, capture faces, enroll a reference and
show stable known/unknown decisions. Check that the configured storage cap is
respected and that capture retention behaves as expected on that device.

For integrations, verify native event readiness and actual Rules behaviour.
Confirm a webhook at the receiving endpoint and MQTT at the broker. Record the
camera model, AXIS OS, application version, package checksum and observed
performance in [VALIDATION.md](VALIDATION.md). Configuration and event tests are
described in [EVENTS.md](EVENTS.md).

Only after these checks should a release describe that camera as supported. A
signature, successful compile and working GUI each prove a different part of the
installation path; recognition stability and event delivery need their own
observed results.
