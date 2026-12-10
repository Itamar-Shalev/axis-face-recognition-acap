# Camera GUI guide — version 0.3.0 development

## Open the application

Install the EAP through **Apps → Add app**, start **Face Recognition Lab**, and
click **Open**. The app uses the camera's administrator login. The relative path
is `/local/face_recognition/index.html`; the same package works with the device's
LAN address, hostname or permitted remote connection.

Before upgrading from 0.1, keep a private backup of the `gallery.json` created by
the previous enrollment workflow. Use **Apps → Add app** to update the existing
**Face Recognition Lab** installation. **Do not uninstall first**: uninstalling
can remove the application's private data.

After the update, open **People** and verify the migrated names and reference
template counts before registering anyone again. Legacy galleries contain
templates without portrait images, so initials instead of a portrait are
expected until you add a GUI reference. An absent portrait alone does not mean
the original templates were lost. Open **Manage** on that person and upload a
clear portrait, or add a new capture to the existing person. Creating the same
name again is rejected.

The UI and inference run on the camera. No internet connection or external web
assets are needed for the interface. An external endpoint is contacted only if
you explicitly configure and enable an integration.

### Saving after an upgrade to 0.2.3

Refresh the application with **Ctrl+F5** after upgrading. Each save now obtains a
short in-memory write session from the same authenticated camera API before
submitting the change. This supports cameras that omit or rewrite the external
origin metadata in their FastCGI handoff. No separate setting or credentials are
needed. Check both enrollment and settings persistence on the actual device.

If a save times out, check whether it took effect before submitting it again;
the interface deliberately does not repeat uncertain writes. If the page asks
to refresh its write session, reload it and try once more. A repeated failure
should be accompanied by the fresh `API request rejected` App log entry.

## Smooth video and analyzed frames

Version 0.2.2 opens a native H.264 stream from the camera's authenticated
`/axis-cgi/media.cgi` endpoint. The initial request is 1280 × 720 at 25 FPS;
1080p is selectable. This stream is independent of the face analyzer. The
requested video rate is not a measured rate or a guarantee: the capture mode,
other streams, network and browser determine the result. The player reports
actual presented-frame FPS when the browser exposes that measurement.

If H.264 cannot start or stalls, the interface tries a bounded native MJPEG
fallback. It stops media connections when paused, hidden or on another page,
and offers reconnect rather than creating an unlimited number of streams.

Choose **Analyzed frames** for exact image/box/name/score alignment. That mode
shows frames actually processed by the analyzer, so its update rate follows
analysis throughput. Browser boxes are deliberately not drawn over unrelated
native video frames. The camera's own native boxes, if present in the stream,
still update at the analysis rate.

## First enrollment

1. Open **Live overview**. Wait until the camera image and frame age are updating.
2. Stand in the intended scene with a clearly visible, sufficiently large face.
   Check the face card's quality reasons. Blue can mean pending confirmation or
   insufficient quality; it does not automatically mean a new person.
3. Open **Face captures**. Select a clear capture, or several captures showing
   modestly different angles of the **same person**. Only eligible captures can
   be registered. Selection is limited to 20 references per person.
4. Choose **Register selected** (or **Register face** for one capture). Under
   **Save as**, choose **A reference for an existing person** if the person is
   already listed in **People**, including after a 0.1 upgrade, and select their
   name. For someone not yet registered, choose **A new person** and enter a
   unique **Person’s name**. Click **Save reference**.
5. Return to **Live overview**. Once current comparisons pass the matching rules
   for the configured consecutive observations, the name appears with the score.
6. Test a second person who is not enrolled, and test looking away or moving out
   of frame. Poor quality must remain distinguishable from an evaluated Unknown.

Captures pass the clear-face policy below before they are saved. Enrollment
uses the embedding extracted from the source image when the capture was made;
it does not re-extract an embedding from the compressed UI thumbnail.

For additional references, select eligible captures and choose the existing
person. Registering captures from different people under one name will degrade
identification; the application cannot know that a user-supplied label is correct.

## People and backups

**People** lists the name, number of reference templates and a reference portrait.
Open **Manage** to edit the name, group memberships and reference collection.
Choose a JPEG, PNG or WebP photo in the upload area, review the preview and add it
to that person. The browser normalizes the upload to a bounded JPEG; the camera
must detect exactly one usable face and extract its SFace reference before the
photo is saved. A failed upload leaves the existing profile unchanged. Uploading
may briefly pause analysis while the camera shares its CPU budget; native live
video remains independent.

The uploaded reference becomes the profile photo. You can choose another saved
reference as the primary photo, or remove an individual reference. Legacy
embedding-only references are listed without invented portraits. At least one
reference must remain; use **Delete person** to remove the entire identity.
Each person can have up to 20 references, with a total of 500 across 100 people.

Use **Manage groups** in Registered people to create, rename or delete named
groups such as **Employees**, **Authorized** or **Suspects**. Membership is set
by you in each person's profile; a person can belong to several groups. Use the
group filter to browse a subset of people. Deleting a group removes its
memberships and leaves the people and their reference images in place. Groups
organize the gallery; they do not automatically judge or assign a person's role.

Deleting a person removes
its active templates and enrolled portraits. Historical capture/event records
are separate observations and retain their original labels until their own
expiry or explicit clearing.

**Export gallery** creates a private JSON backup of names, groups, memberships,
primary portraits, templates and all GUI enrollment reference images.
**Import gallery** validates the model and data,
then replaces the current gallery after confirmation. Legacy schema-1 galleries
from the Python enrollment tool are supported without portraits.

An imported backup restores identities, not camera network settings, webhook
credentials, capture history or broker configuration. Use this to transfer
registered people to another compatible camera after installing the app.

Keep backups outside the public Git repository. Reference images persist until
intentional deletion or gallery replacement; they are not protected from app
uninstallation, a factory reset or storage failure.

## Recognition settings

| Setting | Initial value | Effect |
| --- | --- | --- |
| Detection threshold | 0.80 | Minimum YuNet face-candidate score |
| Match threshold | 0.50 | Minimum best-person cosine similarity |
| Other-person margin | 0.05 | Required separation from the next different registered person |
| Minimum face size | 80 pixels | Minimum source face width and height |
| Minimum eye distance | 24 pixels | Minimum landmark distance in the source image |
| Minimum sharpness | 35 | Laplacian variance on a normalized 128 × 128 grayscale face crop |
| Consecutive observations | 2 | Current accepted outcomes required before recognition/unknown events |
| Event cooldown | 10 seconds | Minimum interval per track between identity events |
| Capture interval | 5 seconds | Minimum interval per track for saved face crops |

## Clear face capture policy

Version 0.2.4 checks quality before writing history. A low-quality or unevaluated
face can still appear in live diagnostics, but no new history JPEG is saved for
it. Five-landmark consistency, clipping and severe face-turn/tilt checks reject
unsuitable crops before encoding them. These are quality heuristics, not a
guarantee that every accepted crop is a useful portrait in every scene.

| Capture setting | Default | Purpose |
| --- | --- | --- |
| Minimum capture detection score | 0.90 | Stronger face-candidate score for saved history |
| Minimum capture face size | 100 px | Minimum source width and height |
| Minimum capture eye distance | 32 px | Sufficient facial detail between the eyes |
| Minimum capture sharpness | 60 | Reject soft crops using normalized Laplacian variance |
| Qualifying observations | 3 | Select the best crop from consecutive qualified observations |
| Duplicate suppression window | 30 seconds | Reduce repeated saves for a known person or a very similar unknown embedding, even if a short-lived track changes |

Capture thresholds apply in addition to the recognition quality checks; the
stricter value wins. The duplicate cache is bounded, and unknown-face suppression
is deliberately conservative. It is not a persistent visitor identity system.
Two different registered people are not merged just because they appear close
together. The profile-upload path uses these same quality thresholds, without
requiring a temporal sequence for a single uploaded photograph.

New capture settings receive these defaults when upgrading an existing 0.2.3
installation. Existing recognition thresholds, stored people, settings and
history are preserved. Previously saved poor crops remain in the history until
normal FIFO eviction or your explicit deletion. **Clear history** deletes
capture history after confirmation; registered reference images are separate.

The sharpness measure has no percentage interpretation. Pose, exposure, blur,
landmark accuracy and distance all affect comparisons. Move closer or improve
the camera view before lowering identity thresholds to compensate for poor
images. A very low match threshold can accept the wrong registered identity.

Changes are saved to camera-private storage and apply to subsequent frames.
Changing settings or the gallery clears pending track confirmations. The app
never treats an old positive match as a current positive result after current
comparisons fail.

## Performance settings

| Setting | Initial value | Effect |
| --- | --- | --- |
| Face detection processor | Auto · DLPU with CPU fallback | Try a packaged calibrated ARTPEC-9 detector; keep CPU detection available when it cannot run |
| Requested analysis FPS | 15 | Source/analysis target, adjustable 1–15; not guaranteed achieved FPS |
| OpenCV CPU threads | 4 | Parallel inference budget, adjustable 1–4 and bounded by available cores |
| CPU detector input size | 640 | 320/480/640; affects only CPU detection; DLPU uses fixed 640 × 384 with padding |
| Identity faces per frame | 5 | Maximum SFace extractions per analyzed frame, adjustable 1–20 |

Analysis always uses the full-source face and mapped landmarks for alignment,
even when the detector operates on a smaller image. The source is a separate
1280 × 720 RGB stream. A bounded latest-frame handoff drops superseded frames
when inference is slower than capture; it does not queue seconds of stale work.

The interface reports detector, recognition, preview and total timings, actual
OpenCV threads, requested analysis rate and skipped capture frames. More threads
or a higher request rate do not establish a faster result. Compare the measured
FPS and timing with a face present, because SFace work is not incurred for an
empty scene. Also check the camera's other analytics and recording workload.

Start with 640 and four threads for the Q1728, then compare 480 if greater
throughput is more important than detection of smaller faces. Keep recognition
quality thresholds unchanged while comparing speed. Lowering quality thresholds
or admitting blurred references is not a performance optimization.

### Detector processor and readiness

The processor status panel reports the detector and recognizer separately.
SFace identity extraction stays on the CPU in 0.3.0, including when face
detection runs on the DLPU. Registered people, portraits and reference embeddings
retain their existing format.

| Selection / status | Behavior |
| --- | --- |
| **CPU** | Use the existing OpenCV detector; useful for a comparable baseline |
| **Auto · DLPU with CPU fallback** | Try the packaged calibrated detector; continue CPU detection while preparing it, or after a load/job failure |
| **DLPU required** | Analyze only with the DLPU; missing/failed acceleration pauses analysis until you select Auto/CPU or correct the candidate |
| **Preparing DLPU** | First camera compilation can take minutes; a loaded model alone does not mean inference succeeded |
| **DLPU active** | A real `a9-dlpu-tflite` job and its decoded outputs have succeeded |
| **CPU fallback / DLPU unavailable** | Read the reported reason; CPU fallback is never presented as accelerated detection |

**The default 0.3.0 development package contains no calibrated DLPU candidate.**
Its Auto setting therefore reports CPU fallback. Increasing FPS or CPU threads
does not convert an ONNX model or activate the accelerator. A candidate must be
prepared with real representative images and included in a new package.

The accelerator worker has a five-minute load deadline and a three-second job
deadline. Ordinary worker/service stalls are contained; native video and the
API remain usable. After a failure, select CPU and then Auto to retry, or remain
on CPU while investigating the App log. Avoid repeatedly retrying a model the
camera compiler rejects. If **DLPU required** paused analytics, selecting Auto
or CPU resumes the CPU path.

Use the displayed preparation time, latest DLPU job and whole-detector time for
different measurements: the detector stage also includes resize, quantization,
interprocess transfer and postprocessing. None of these is a DLPU-utilization
percentage. See [the acceleration guide](ARTPEC9_ACCELERATION.md) for calibration,
installation and repeatable measurement steps.

## History and capacity

Set the maximum retention age from 1 to 90 days, capture count from 50 to 10,000,
and history capacity from 16 to 1,024 MiB. Defaults are 90 days, 2,000 captures
and 128 MiB. Storage remains app-private internal storage in this version.

FIFO removes the oldest captures when **any** configured limit is reached. The
app also reserves 32 MiB of free filesystem space. If it cannot save, the GUI
reports a storage warning while inference continues. Enrolled images are copied
into a separate directory and are not included in history eviction.

The browser displays the newest 100 captures, with the full stored count in the
status area. It does not yet provide paging/search across the entire archive.
The event list shows the newest 100 of the latest 500 persisted event records.
Event writes are buffered for up to 10 seconds; sudden power loss can lose the
last unflushed event records. Capture and gallery writes are atomic.

## Events and MQTT

Enable the required outputs in **Settings**. For webhooks, set the HTTP(S) URL
and optional bearer token; save before using **Send webhook test event**. A queued test is
not delivered until its result says so. The UI distinguishes AXIS event-service
acceptance from HTTP acknowledgement and broker receipt.

For MQTT, configure the device's broker under **System → MQTT**, then use
**Check MQTT status** and the explicit **Enable Face Lab publishing** action.
The action merges the application's event filter into the latest camera
publication configuration and preserves existing filters and options. Use a
subscriber to verify that an actual recognition event reaches your broker.

See [EVENTS.md](EVENTS.md) for payloads, filter syntax and receiver examples.

## Device acceptance test

After upgrading from 0.1, verify the new version independently:

1. **Open and authentication:** administrator succeeds; a viewer cannot access
   app data or mutation endpoints.
2. **Video:** check native playback and pause/reconnect; distinguish requested
   video FPS from actual analysis FPS. In analyzed-frame mode, boxes align with
   their image after movement/reconnect and stale data is labeled.
3. **First enrollment:** select 2–3 usable captures, register one person and see
   the name on later current frames.
4. **Unknown and quality:** test an unregistered person and poor/turned-away
   faces. Record missed matches and wrong matches separately.
5. **Persistence:** restart the app; names, templates, portraits and settings
   remain. Export and import a backup on a spare/test camera when available.
6. **Retention:** lower the history count/capacity, collect enough captures and
   confirm older history expires while registered portraits remain.
7. **Rules and webhook:** verify native conditions in camera Rules and confirm a
   receiver gets a real face event with the expected event ID and score fields.
8. **MQTT:** verify camera-reported status and an actual received message; API
   acceptance alone is insufficient.
9. **Load:** compare the stage timings and actual FPS with zero, one and several
   faces; check frame age, app log and storage over an extended run with other
   installed analytics enabled. Changes to CPU/FPS settings must persist after
   restart, and source frames must not accumulate in a delayed queue.

A second ARTPEC-9 model needs the same acceptance steps. The user confirmed the
signed CPU release 0.2.4 works on Q1728, P3288-LVE and Q6355-LE with OS 13.0.114;
that report does not validate a new accelerated build. The app has no liveness
feature or established biometric error rates.
