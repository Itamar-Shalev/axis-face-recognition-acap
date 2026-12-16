# Distributing Face Recognition Lab 0.4.1 on ARTPEC-9 cameras

The application package contains program code, GUI assets, public model files
and licenses. It must not contain enrolled identities, reference photographs,
captured faces, webhook tokens, camera addresses or device ownership keys.
Each new camera starts with its own settings and gallery; enroll through its GUI
or deliberately import a private gallery backup.

Version 0.4.1 preserves the application name and SFace gallery format. A new
build requires fresh device acceptance and an AXIS signature for ordinary
installation. Verify the package version and checksum before distributing it.

## Upgrade an existing installation

Back up the gallery privately before updating in place through **Apps → Add app**.
Keep the existing vendor identity. Uninstalling can remove the app's private data.
After upgrading, verify the gallery, group memberships, references and saved
settings. Use HTTPS for encrypted AES-256-GCM gallery backups. The camera limits
the serialized payload to 63 MiB. Restore previews support merging new people or
replacing the gallery. See the [camera guide](GUI_GUIDE.md) for details.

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

## Include the calibrated detector from signed 0.4.0 or 0.3.0

Keep the original signed installer outside the checkout. From the repository
root, supply the exact vendor values from the signing account and the path
to the original signed installer.

```powershell
py .\scripts\build.py --vendor-id YOUR_ACTUAL_VENDOR_ID --vendor "Exact portal vendor name" --reuse-detector-from "..\signed_Face_Recognition_Lab_0_4_0_aarch64.eap"
```

The helper checks the full archive against the SHA-256 digest for 0.4.0
`a606b702bf4bef8a562fcce1ec1e130d71000bceb799257324e3258f361738b4`
or 0.3.0
`40cc4216ccfbc809c4e3457482181d8d46529023c4d82419ad1f522dbe534b41`
and verifies the model and runtime contract separately. It copies only
`model/yunet_int8.tflite` and `model/yunet_runtime.json` from that archive.
This content check applies to these two known files. It cannot verify other AXIS
signatures or transfer a signature to 0.4.1. The resulting EAP is unsigned.
Use the signing process above before ordinary installation.

## Build with a newly calibrated detector

Choose this path when you have a new real-image calibration. The
`--dlpu-candidate-dir` and `--reuse-detector-from` options are mutually exclusive.
Follow [the local calibration workflow](ARTPEC9_ACCELERATION.md), then build
from the repository root.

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
overlay, AXIS Event, HTTP and networking facilities. Version 0.4.1 also links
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

Check the native browser resolution and the actual VDO source independently.
On a 4K device, verify a 3840 × 2160 source before claiming 4K face crops.
On smaller devices, verify fallback and the reported dimensions. Measure
adaptive throughput, skipped frames, and actual detector backend under load.
SFace stays on the CPU. Run the [camera pipeline checklist](CAMERA_PIPELINE.md).

For integrations, verify native event readiness and actual Rules behaviour.
Confirm a webhook at the receiving endpoint and MQTT at the broker. Record the
camera model, AXIS OS, application version, package checksum and observed
performance in [VALIDATION.md](VALIDATION.md). Configuration and event tests are
described in [EVENTS.md](EVENTS.md).

Only after these checks should a release describe that camera as supported. A
signature, successful compile and working GUI each prove a different part of the
installation path; recognition stability and event delivery need their own
observed results.
