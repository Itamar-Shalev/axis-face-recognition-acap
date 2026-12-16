# Camera pipeline in 0.4.1

## Verify which image supplies a face

The native browser stream and the camera application negotiate video independently. A 4K browser picture alone cannot establish the dimensions the application received. Check both the browser's decoded resolution and **Face source** in Live. For the latter, the authenticated `api.cgi?op=state` response reports `camera.width` and `camera.height` from accepted VDO frames. Check `status.running` and `status.frame_age_seconds` before trusting these dimensions.

| Stage | What to expect |
|---|---|
| Native live video | Camera and browser capabilities determine the displayed stream. |
| Camera source | Auto selects the highest pixel count advertised by VDO for input 1, bounded to 3840 × 2160 or its portrait equivalent. |
| Face detection | The calibrated ARTPEC-9 YuNet candidate uses a 640 × 384 canvas. CPU YuNet uses the configured longest edge up to 640 pixels. |
| Alignment and face storage | The application transforms all five landmarks and the box back to the original frame, then uses its pixels for SFace alignment and the JPEG crop. |
| Synchronized analysis preview | On demand, the application encodes up to eight JPEGs per second with a longest edge up to 1280 pixels. |

A face measuring 280 × 350 pixels on a 4K frame can produce a 280 × 350 JPEG. Increasing the crop limit beyond 350 does not add detail to that face. The default crop limit is 640 pixels, configurable from 160 to 1280. Initial JPEG quality is 90 and can be set between 55 and 95. Each face file has a 256 KiB budget. Detailed frames may require lower JPEG quality or a smaller crop to fit. Disabling capture storage skips live crop encoding. An explicit photo enrollment still creates the reference selected by the operator.

## Read the three frame rates

- **Smooth camera video** shows how quickly the browser displays the independent camera stream. Selecting Max here leaves the analysis ceiling unchanged.
- **Analysis speed** measures completed frames over a rolling interval of roughly two seconds. `status.fps` reads zero if analysis stops or the latest frame is at least five seconds old. Use the longer benchmark to compare builds.
- **Analyzed frames + boxes** shows a subset of processed frames. The JPEG encoder starts idle and serves all viewers at a shared limit of eight frames per second. The zone editor can also request a frame. Native video, compatibility MJPEG, diagnostics and ordinary state polling leave this encoder idle on their own.

### Synchronized preview clients

1. Read `api.cgi?op=state`. When `status.preview` is null and analysis is running, request `api.cgi?op=frame&seq=N` with the current positive `status.frame_seq`. A valid sequence request renews demand for three seconds. A first request can return HTTP 404 (`frame_expired`) while the encoder starts.
2. Poll state again. Use `status.preview.frame_seq` for the JPEG and `status.preview.faces` for its boxes. The top-level `faces` can already describe a newer observation. On expiry, discard the stale image and boxes and fetch the latest metadata.
3. Stop requesting frames when the preview closes. The cache holds at most three JPEGs for up to three seconds. Allow more than three seconds after the last request from **all** viewers before measuring idle performance.

## Source selection and recovery

The application calls [VDO channel discovery](https://developer.axis.com/acap/api/src/api/vdostream/html/vdo-channel_8h.html) for NV12 and packed RGB24. At equal sizes NV12 uses half the queue memory of RGB24 and takes priority. Contiguous NV12 and RGB24 are supported. The application checks actual width, height, format, row pitch, frame size and capacity before processing. It returns each VDO buffer after copying its rows and keeps at most one pending frame.

Changing the source stops the producer, clears old tracks, and renegotiates the stream while keeping the web API available. When a high-resolution stream cannot start at the target rate the application tries a lower initial rate before reducing dimensions. If discovery returns no usable sizes, the previous 1280 × 720 RGB path provides a compatibility attempt. An interrupted stream triggers recovery. Check these fields under `status.performance`.

| Field | Meaning |
|---|---|
| `capture_request` | Saved source preference, including `auto` |
| `capture_resolutions` | Bounded sizes advertised by VDO across supported formats |
| `capture_note` | Active pixel format and any fallback or rejected rate change |
| `capture_copy_ms` | VDO copy time in the parallel producer thread. Adding it to processing time can double-count work. |
| `sparse_nv12`, `source_ms` | Whether selective conversion ran, and time spent preparing source pixels |
| `preview_encoded`, `preview_ms` | Whether this frame produced a synchronized JPEG and how long encoding took |
| `preview_width`, `preview_height` | JPEG dimensions for this frame, zero when encoding was skipped |
| `target_fps`, `requested_fps` | Last applied stream target and user ceiling |
| `skipped_capture_frames` | Superseded pending frames since the application started |
| `tile_passes`, `excluded_faces` | Additional regional passes and excluded candidate detections in this frame |
| `motion_paused` | Whether a scene change temporarily suspended analysis |

### Selective NV12 conversion

**Diagnostics → Pixel conversion** reports **Selective NV12** for eligible 3840 × 2160 landscape NV12 frames. This requires active DLPU detection, no extra tiles, the movement guard off and no synchronized JPEG due for that frame. **Max quality** enables tiles even when the separate checkbox is clear.

The detector samples the central four pixels of each 6 × 6 block, converts them with their original chroma and applies bilinear rounding. The resulting 640 × 360 image fits inside the 640 × 384 YuNet canvas. Once detections survive filtering, the application converts a chroma-aligned rectangle covering the accepted crops and the pixels needed for five-landmark alignment. Face measurements, SFace and JPEG storage retain the original source detail. Widely separated faces can require most of the frame.

Other input sizes and formats, tiled scans, motion checks and frames due for preview use full conversion. If DLPU detection falls back to CPU, the application prepares the full image for that observation.

## Tune processing speed

The user ceiling is 1–30 analysis frames per second. Adaptive profiles sample complete processing time, including conversion, detection, CPU recognition, preview encoding and publication. Balanced and Max performance evaluate 2–30 frames per window, about one second at the target rate. Eco and Max quality evaluate 4–30 frames. The controller lowers the target when the frame budget is exceeded or more than one pending frame is lost per ten processed frames. After backing off, Balanced and Max performance wait for a healthy window before ramping up again. Increases depend on spare time and a window without drops. The percentages below are **policy targets** for how much of each frame interval the application may spend processing. They do not measure processor utilization.

| Profile | Initial target, subject to ceiling | Frame interval budget | Additional behavior |
|---|---:|---:|---|
| Eco | 5 FPS | 55% | Capped at 5 FPS |
| Balanced | 5 FPS | 75% | Default, increases by up to 3 FPS per window |
| Max performance | 10 FPS | 96% | Increases by up to 5 FPS per window |
| Max quality | 5 FPS | 82% | Enables the rotating regional detector pass |
| Custom | Configured rate | Fixed request | No adaptive adjustment |

Compare `status.fps` with `status.performance.target_fps` for actual throughput. The [VDO stream API](https://developer.axis.com/acap/api/src/api/vdostream/html/vdo-stream_8h.html) can reject an update. In this case the application retains the last accepted target and reports the refusal. Verify `status.acceleration.state` and `detector_backend` after real frames arrive. A validated Larod model must complete inference before the application reports DLPU detection. SFace runs on the CPU to retain the existing gallery format.

### Compare two runs

Keep **Diagnostics** visible for each 60-second test. Hold the source, scene, gallery, CPU threads, profile and ceiling fixed. First close synchronized previews, wait for demand to expire and run the test. Repeat with a second visible viewer using **Analyzed frames + boxes**. Export both JSON reports.

- `analysis_fps` uses the difference in processed frame counts over elapsed device uptime. `sampled_frame_ms` summarizes distinct frames seen during polling, so its median and 95th percentile describe a sample.
- `preview_encoded_samples` and `sparse_nv12_samples` count sampled frames with each flag set. Preview timing statistics include only sampled encodes. A cached preview can still be visible during a frame that skipped encoding.
- Compare `total_ms`, skipped frames and resource use as well as FPS. Detector time already includes the DLPU job. Publication and deferred crop encoding can also contribute to the total.

## Choose sharper captures

Start with **Settings → Capture quality → Minimum capture focus** at 55. This 0–100 score estimates resolved detail in the central 96 × 96 region of a normalized 128 × 128 grayscale face. It compares edges at two smoothing scales and accounts for noise. A grainy or motion-blurred face can pass the older sharpness check yet fall below this threshold.

The threshold applies to newly saved face images and uploaded references. Live recognition and events still use their existing quality checks. Setting `capture_min_focus` to 0 disables only the added focus threshold. Disabling capture storage skips the extra live focus and JPEG work.

For a stable burst, the default confirmation count is three qualifying frames (`capture_confirm_frames`, 1–10). Candidate ranking gives focus 70% weight and overall quality 30%. The application encodes a JPEG only for a new best candidate. Under `status.capture_policy`, `crop_encodes` counts encoding attempts and `saved` counts stored captures. `focus_rejected` is included in `quality_rejected`.

Inspect the original JPEG in **Face captures**. Older entries may lack `quality.focus` and keep their original images. Compare daylight, motion and low light separately. Raise the threshold gradually if soft images still pass, then check how many useful encounters have no saved photo.

## Improve detections for a specific view

- **Tiling** adds one overlapping quadrant to the full-frame detector pass when the source's longest edge is at least 1000 pixels. All four quadrants are covered over four processed frames. Candidates touching internal tile boundaries are discarded and overlapping results are merged. Tiling can improve sampling of distant faces at a cost in latency. Measure with the intended scene.
- **Zones** use normalized coordinates. When include zones exist, a face's center must fall within one. The first matching include zone supplies the label. The strictest applicable minimum size wins. An overlap with an exclusion zone always suppresses the candidate before recognition. Zones affect analytics only. Use the camera's privacy masks to obscure regions in the original video.
- **Quality score** is a 0–100 ranking derived from detection confidence, face and eye size, focus, exposure, contrast and landmark geometry. It is independent of the similarity score. A floor of zero leaves the existing geometry, sharpness, exposure and size checks active. Auto lighting adapts to measured brightness. Selecting IR uses more permissive low-light exposure bounds and leaves camera settings unchanged.
- **Pause on motion** checks for widespread changes across the view and waits 750 ms after the last such change. Rapid lighting changes can also trigger this heuristic. It reads image differences only and cannot determine an absolute PTZ position.
- **Camera overlay** controls the camera-wide bounding boxes. A busy overlay service leaves recognition running while the application retries the overlay.

## Hardware acceptance checklist

1. Back up the gallery on a test device, record its model and AXIS OS version, and check that existing references remain usable after upgrading.
2. On a 4K camera, compare native decoded dimensions with VDO dimensions. Switch to 1080p and back during operation. Check that the frame sequence advances and that measurements and crops remain aligned near every edge.
3. Repeat on a non-4K camera. Check for accurate capability labels, an appropriate fallback and the absence of artificial enlargement in stored crops.
4. Benchmark the same representative, consented scene in each profile and compare measured FPS, dropped frames, detector/recognition time, memory and event latency. Record CPU fallback separately from confirmed DLPU results.
5. Test small, moving and partially clipped faces, neighboring people, day and IR lighting, zone crossings, camera movement and sustained load. Evaluate false accepts and false rejects separately on labeled samples before tuning thresholds.
6. Verify that excluded regions generate no matching events or saved crops. Disable capture storage and verify that its count does not grow. Confirm that source interruption, recovery, and application restart leave no stale overlays.
7. Check device logs, RAM, camera recording quality and storage growth during 24-hour and 72-hour soak tests. Keep face images, templates, private endpoints and identifying event data out of shared reports.

See the [validation record](VALIDATION.md) for synthetic comparisons and the 0.4.0 device baseline. Real throughput, platform limits and recognition accuracy must be measured on the target device.
