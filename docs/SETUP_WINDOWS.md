> **Version 0.2:** normal enrollment and settings are now in **Apps → Face Recognition Lab → Open**. Start with the [GUI guide](GUI_GUIDE.md). This page preserves the optional computer-side build and legacy enrollment workflow. Do not overwrite a GUI-managed gallery via SSH unless you intend to replace its reference-image associations.

# Windows setup: from source to the camera

Target: AXIS Q1728, ARTPEC-9, AXIS OS **13.0.114**.
Replace `CAMERA_IP` and `YOUR_VENDOR_ID` with your local values. Camera addresses
and credentials are deliberately absent from the public project.

## 1. Prepare your computer

Install:

- [Git for Windows](https://git-scm.com/downloads/win)
- [Python 3.10 or newer](https://www.python.org/downloads/windows/)
- [Docker Desktop](https://docs.docker.com/desktop/setup/install/windows-install/)
- [Visual Studio Code](https://code.visualstudio.com/) (recommended editor)

Select the WSL 2/Linux-container setup in Docker Desktop and follow its prompts.
Open Docker Desktop and wait until the engine is running. In PowerShell check:

```powershell
git --version
py --version
docker version
```

`docker version` must show a reachable server as well as the client. If Docker
requests WSL installation or an operating-system restart, complete that first.

For a computer without Docker, use the manual GitHub Actions build in the README.
Python is still useful locally for enrolling people and transferring the gallery.

## 2. Prepare Developer Mode

AXIS OS 13 requires signed apps by default. Use Axis's sanctioned Developer Mode
workflow to install this unsigned development package:

1. Sign in to the [Axis Developer Mode page](https://www.axis.com/support/acap-developer-mode).
2. Supply the camera serial number and Owner Authentication Key (OAK) there.
3. Download the camera-specific Developer Mode EAP.
4. Open `https://CAMERA_IP/index.html#apps` and install it with **Add app**.
5. Open Developer Mode and copy its `vendorId` exactly, including letter case.

The build script accepts the current 10-character hexadecimal vendor ID. It
changes the manifest only in a temporary build directory. Your tracked manifest
keeps its placeholder.

Official instructions: [Axis Developer Mode](https://developer.axis.com/acap/get-started/set-up-developer-environment/set-up-device-advanced/#developer-mode).

## 3. Get and build the project

```powershell
git clone https://github.com/Itamar-Shalev/axis-face-recognition-acap.git
cd axis-face-recognition-acap
py scripts/build.py --vendor-id YOUR_VENDOR_ID
```

If you received a ZIP before publication, extract it and open PowerShell in the
folder containing `README.md`; then run the build command there.

The first build downloads the public model files, the SDK image and OpenCV source.
It compiles OpenCV and the app for the camera. Subsequent builds can reuse Docker
cache. The default two compilation jobs limit memory usage. If needed:

```powershell
py scripts/build.py --vendor-id YOUR_VENDOR_ID --jobs 1
```

Expected output directory:

- One `.eap` application package
- Package license text
- `SHA256SUMS`

An `.eap` is produced only after the target build succeeds. A model `.onnx` file
and a repository ZIP cannot be installed as ACAP applications.

## 4. Install and confirm detection

1. Open the camera's **Apps** page.
2. Choose **Add app** and select the generated `.eap` from `dist/`.
3. Start **Face Recognition Lab**.
4. Open **App log** and check for the startup messages.
5. Open **Video → Stream**, face the camera, and check for boxes.

At this point, a missing enrollment gallery is expected. The app explicitly
reports detection-only mode and draws blue boxes. Start with normal rotation,
one face, a short distance, and even illumination.

## 5. Enroll yourself

Create `private/photos/itamar/` inside the project. Put a few clear photos of
yourself there, each containing only your face. The script accepts 1–20 references
per person. It rejects photos with no face or multiple faces instead of choosing
someone automatically.

Create a Python environment and install the pinned OpenCV package:

```powershell
py -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r requirements-enroll.txt
.\.venv\Scripts\python.exe scripts/enroll.py --name "Itamar" --images private/photos/itamar
```

These commands call the environment's Python directly, so PowerShell activation
policy changes are unnecessary. The script creates `private/gallery.json` only
after all references validate.

### Close-up reference photographs

Use the current `scripts/enroll.py`. It detects faces on an aspect-preserving
copy with a longest edge of at most 640 pixels, then maps the box and all five
landmarks back to the alignment image (at most 1600 pixels on its longest edge).
The original photographs are not modified. The detected face must still be at
least 50 pixels on its smaller side in the detection image.

Earlier versions detected directly on the larger image and could report zero
faces even in a clear close-up. YuNet's upstream documentation describes a
limited range of face sizes relative to its input image; a larger input is not
always better for this model. See the [official YuNet model notes](https://github.com/opencv/opencv_zoo/blob/main/models/face_detection_yunet/README.md).

If you downloaded a repository ZIP before this fix, replace just
`scripts/enroll.py` with the current version and rerun the enrollment command.
The existing virtual environment, downloaded models and camera EAP can be used.
If all references pass, the final output starts with `Saved` and reports the
template and person counts. A failure leaves any existing gallery unchanged.

For another consenting participant, use a separate folder and display name:

```powershell
.\.venv\Scripts\python.exe scripts/enroll.py --name "Lab Participant" --images private/photos/participant
```

To replace your own references:

```powershell
.\.venv\Scripts\python.exe scripts/enroll.py --name "Itamar" --images private/photos/itamar --replace
```

The gallery contains face embeddings and names. Keep it and the original photos
local; neither belongs in the public repository.

## 6. Enable the application's SSH account

After installing the app while Developer Mode is enabled:

1. Open **System → Accounts → SSH accounts**.
2. Enable SSH.
3. Find the dynamic app account **`acap-face_recognition`**.
4. Set its SSH password using **Update SSH account**.

Use this application account, which has access to its own application directory.
Do not substitute the ordinary web administrator account and assume its SSH
permissions are the same.

Reference: [SSH access for an application user](https://developer.axis.com/acap/get-started/set-up-developer-environment/set-up-device-advanced/#enable-ssh-access-for-the-application-user).

## 7. Upload the gallery and restart

```powershell
py scripts/deploy_gallery.py --host CAMERA_IP --gallery private/gallery.json
```

The normal OpenSSH prompt may ask you to verify the camera's host key and enter
the application's SSH password. The upload uses SSH directly, not an SFTP server.
The fixed destination is:

`/usr/local/packages/face_recognition/localdata/gallery.json`

Stop and start the app from the camera Apps page. The log should show the number
of enrolled people and reference templates. Face yourself toward the camera:

- **Green box + your name in App log:** accepted match.
- **Orange box + Unknown:** no sufficiently clear match.
- **Blue box:** not evaluated for identity.

The initial similarity threshold is 0.5 with a 0.05 ambiguity margin. Test both
yourself and an unregistered person before drawing conclusions about accuracy.

## Troubleshooting

| Symptom | Next check |
| --- | --- |
| Docker command or engine missing | Start Docker Desktop and confirm `docker version` shows Server |
| App installation rejected | Developer Mode, exact vendor ID, OS 13.0.114, and current manifest schema |
| Model size/hash error | Remove only the failed cached public model and retry its download |
| Enrollment reports zero faces in a clear close-up | Use the current `scripts/enroll.py` with the 640-pixel detection input; confirm the exact filename and error if it still fails |
| No boxes | App log, video input, image rotation, permissions, and sufficiently visible faces |
| No recognition | Gallery upload path, enrolled people count, and app restart |
| Face always Unknown | Reference quality, image size, lighting, viewpoint, and score logs |
| SSH permission denied | Enable and set the password for `acap-face_recognition` specifically |
| App stops after gallery replacement | Gallery validation error in App log; rebuild the gallery using this version |
| Inference is slow | Compare requested and processed FPS; reduce faces per frame and review other running apps |

Record the results in [VALIDATION.md](VALIDATION.md). Names in logs do not imply
that text labels have been burned into the video stream.
