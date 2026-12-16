# Face Recognition Lab 0.4.1 camera guide

## Install or upgrade

1. Keep a private gallery backup before upgrading. For a legacy installation, keep the original `gallery.json` or GUI export. Uninstalling the existing app can delete its data.
2. In **Apps → Add app**, install the compatible EAP over the existing application. Check [distribution and signing](DISTRIBUTION.md) for the difference between development and signed packages.
3. Start **Face Recognition Lab** and select **Open**. The application runs on the camera under `/local/face_recognition/index.html`. Use the administrator login and HTTPS. Refresh with **Ctrl+F5** after an upgrade.
4. Verify the version, names, groups, references, thresholds and event settings before resuming use. Older embedding-only profiles may have initials in place of a portrait.

Writes use a temporary session obtained from the authenticated camera API. If a save times out, refresh and check the result before repeating it. For repeated failures, check the application log for a recent `API request rejected` entry.

## Check both video paths

**Live video** uses the camera's native H.264 or MJPEG stream. Auto discovers camera resolutions and attempts the largest supported mode, including 3840 × 2160 where advertised. Check the decoded dimensions and presented FPS when available. Use pause, reconnect, fullscreen, digital zoom or snapshot to inspect a scene. A snapshot can contain sensitive details.

**Face image source** independently selects the VDO stream used for recognition. Auto prefers the largest advertised NV12 or RGB24 source up to 4K. Check **Face source** and the diagnostics panel for actual dimensions, fallback details and measured analysis FPS. A 4K browser stream alone does not establish a 4K analysis source.

**Analyzed frames** shows synchronized boxes, scores and names. The shared encoder starts on demand, so the first image may take a moment. This JPEG preview is limited to a 1280-pixel longest edge to save CPU time. The application maps landmarks back to the original VDO frame for recognition and saved crops. The default JPEG crop limit is 640 pixels, adjustable from 160 to 1280. Small faces keep their original size. Each file has a 256 KiB budget.

## Register and manage people

1. In Live, verify that the frame age updates. Ask a consenting participant to face the camera in the intended lighting. Check the face card for clipping, pose, blur and exposure warnings.
2. In **Face captures**, select one or several clear examples of the same person and choose **Register selected** or **Register face**.
3. Choose a new unique name or add references to an existing profile. Review potential duplicate warnings. Enrollment uses the embedding already extracted from the source frame.
4. In **People**, open **Manage** to edit notes, groups, recognition status and UTC validity dates. Only enabled profiles within their validity period participate in matching. Choose a primary portrait or remove unwanted references. Keep at least one reference for each retained profile.
5. To add a photo, choose JPEG, PNG or WebP and review the preview. The browser prepares a bounded JPEG. The camera must find exactly one usable face. Upload processing shares CPU time with analytics.
6. Test the profile with a fresh observation. Also check a person outside the gallery and a poor-quality image. **Ambiguous** indicates competing identities without enough separation. Ambiguous samples do not produce confirmed identity events or saved crops.

The gallery accepts up to **1,000 people**, **2,000 templates total**, **20 references per person** and **50 groups**. Actual capacity depends on storage and backup size. Group membership is assigned by the operator. Deleting a profile removes its active references. Earlier history retains the labels recorded at the time until expiry or deletion.

## Protect and restore the gallery

- Open the camera over HTTPS and choose **Encrypted backup**. Use a unique passphrase of at least 12 characters. The browser derives a key with PBKDF2-SHA-256 and encrypts the `.flab` file with AES-256-GCM. Store the passphrase separately. It cannot be recovered.
- The camera limits the serialized backup payload to **63 MiB**. The browser checks the file against a 64 MiB limit. Large portraits may reach the backup budget before the template count limit. Test a backup early and again after adding many photos.
- Choose **Restore** and review the preview counts before confirming. **Merge new people** skips existing names or IDs and associates matching group names. **Replace gallery** overwrites the current profiles and references. Only restore trusted legacy JSON files, which may contain plaintext biometric data.
- The backup covers gallery identities, groups, notes, references and enrolled images. Network and integration settings, secrets and historical observations stay separate. Encryption protects the downloaded backup. The authenticated camera API and camera storage still handle the underlying gallery data.

## Tune recognition and capture

| Fresh-install setting | Default | Purpose |
| --- | ---: | --- |
| Detection threshold | 0.80 | Minimum YuNet candidate score |
| Match threshold | 0.50 | Minimum best-person cosine similarity |
| Other-person margin | 0.05 | Required separation from the next different person |
| Face size / eye distance | 80 / 24 px | Minimum source detail |
| Sharpness | 35 | Laplacian variance on a normalized 128 × 128 grayscale crop |
| Minimum quality score | 0 | Optional additional 0–100 quality gate |
| Confirmations | 2 | Consistent accepted comparisons before an identity event |
| Event cooldown / capture interval | 10 / 5 s | Per-track event and image spacing |
| Capture score / face size / eye distance / sharpness | 0.90 / 100 px / 32 px / 60 | Additional gates for saved faces |
| Minimum capture focus | 55 | Noise-aware detail score from 0 to 100 for stored images and uploaded references |
| Capture confirmations / duplicate window | 3 / 30 s | Best qualified crop and duplicate suppression |

Focus affects new saved photos and uploads. If blur persists, try 60 or 65 and check for missed captures. Set it to zero to remove the extra cutoff. Each burst ranks qualified frames by 70% focus and 30% quality. Older images without a focus measurement keep their history.

Borderline matches can require an extra confirming observation. A quality score ranks image usefulness, while similarity describes a comparison with an enrolled identity. Neither establishes liveness or a calibrated probability. Test representative day and night samples before changing thresholds.

Draw inclusion and exclusion zones in the live editor. The face center must fall within an inclusion zone when any exist. An exclusion overlap takes precedence. Zones restrict analysis only. Use the device's privacy masks to obscure video. **Pause on motion** temporarily suppresses analysis after widespread scene changes, including possible lighting shifts.

## Measure performance

Start with **Balanced**, a 15 FPS ceiling, four OpenCV threads and up to five identity checks per frame. The ceiling is adjustable from 1 to 30 FPS. Eco caps analysis at 5 FPS. Performance increases the rate more aggressively. Quality adds a rotating tile pass for distant faces. Custom requests a fixed rate. Other profiles adapt to observed work time and skipped frames.

Use Diagnostics to compare equivalent scenes with zero, one and several faces. Record actual FPS, dropped frames, detector and recognition times, CPU load and memory. A request or a loading model does not establish acceleration.

- **CPU** uses OpenCV YuNet with a configurable longest edge up to 640 pixels.
- **Auto** tries a packaged calibrated ARTPEC-9 detector and keeps CPU fallback available. A build without a candidate runs CPU detection.
- **DLPU required** pauses detection if the model cannot run. Select Auto or CPU to restore fallback. **DLPU active** requires successful inference and output decoding on the camera. The calibrated detector uses 640 × 384 input. SFace continues on the CPU for gallery compatibility.

See [camera pipeline and hardware checks](CAMERA_PIPELINE.md) and [acceleration](ARTPEC9_ACCELERATION.md).

## Search and retain history

**Face captures → Filters** searches the full retained archive, including older pages beyond the latest 100 records in Live. Filter by person, group, UTC dates, zone, quality, similarity or review status. Use **Previous**, **Next** and **Refresh** to inspect results. Review a crop and flag a wrong result without changing the enrolled identity. **Results CSV** includes every matching page. Selected JPEGs can be downloaded as a ZIP. These exports are unencrypted.

History defaults to 90 days, 2,000 captures and 128 MiB. Limits are configurable from 1–90 days, 50–10,000 captures and 16–1,024 MiB. The oldest captures expire when any limit is reached. The camera reserves 32 MiB of free space. Enrolled references are stored separately. Capture saving and event history can be switched off independently. Existing records remain subject to retention or explicit deletion.

## Events, MQTT and Node-RED

1. Enable the required AXIS or webhook outputs in Settings. Configure the destination and optional bearer token. Prefer HTTPS. Up to two HTTPS mirrors can receive copies.
2. Configure up to 16 routing rules for identity, recognized, unknown, count, fault or recovery events. Use applicable person, group, zone, score, count, UTC schedule and cooldown conditions. With no rules, enabled channels receive all stable recognized and unknown events. After adding rules, only matching decisions go out. Presence and manual tests remain separate. Check identity redaction before transmitting data.
3. Save and send a webhook test. Verify actual receipt and acknowledgements. When enabling retries, deduplicate deliveries by event ID.
4. For MQTT, configure the broker under **System → MQTT**. Check MQTT status, enable Face Lab publishing and verify a real message with a subscriber. Check native conditions separately in AXIS Rules.
5. Import the [Node-RED example](face-lab.json) into a test workspace and review its settings before deployment. Follow the [events guide](EVENTS.md) to verify the complete route.

Before deployment, test restart persistence, restore on a spare camera, retention, recognition and false matches, event delivery, and sustained load with other camera analytics enabled. Record results separately for each hardware and firmware combination.
