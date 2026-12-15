# Camera pipeline in 0.4.0

## Verify which image supplies a face

The native browser stream and the camera application negotiate video independently. A 4K browser picture alone cannot establish the dimensions the application received. Check both the browser's decoded resolution and **Face source** in Live. For the latter, the authenticated `api.cgi?op=state` response reports `camera.width` and `camera.height` from accepted VDO frames. Check `status.running` and `status.frame_age_seconds` before trusting these dimensions.

| Stage | What to expect |
|---|---|
| Native live video | Camera and browser capabilities determine the displayed stream. |
| Camera source | Auto selects the highest pixel count advertised by VDO for input 1, bounded to 3840 × 2160 or its portrait equivalent. |
| Face detection | The calibrated ARTPEC-9 YuNet candidate uses a 640 × 384 canvas. CPU YuNet uses the configured longest edge up to 640 pixels. |
| Alignment and face storage | The application transforms all five landmarks and the box back to the original frame, then uses its pixels for SFace alignment and the JPEG crop. |
| Synchronized analysis preview | The application encodes a separate JPEG with a longest edge up to 1280 pixels to limit CPU and memory use. |

A face measuring 280 × 350 pixels on a 4K frame can produce a 280 × 350 JPEG. Increasing the crop limit beyond 350 does not add detail to that face. The default crop limit is 640 pixels, configurable from 160 to 1280. Initial JPEG quality is 90 and can be set between 55 and 95. Each face file has a 256 KiB budget. Detailed frames may require lower JPEG quality or a smaller crop to fit. Disabling capture storage skips live crop encoding. An explicit photo enrollment still creates the reference selected by the operator.

## Source selection and recovery

The application calls [VDO channel discovery](https://developer.axis.com/acap/api/src/api/vdostream/html/vdo-channel_8h.html) for NV12 and packed RGB24. At equal sizes NV12 uses half the queue memory of RGB24 and takes priority. Contiguous NV12 and RGB24 are supported. The application checks actual width, height, format, row pitch, frame size and capacity before processing. It returns each VDO buffer after copying its rows and keeps at most one pending frame.

Changing the source stops the producer, clears old tracks, and renegotiates the stream while keeping the web API available. When a high-resolution stream cannot start at the target rate the application tries a lower initial rate before reducing dimensions. If discovery returns no usable sizes, the previous 1280 × 720 RGB path provides a compatibility attempt. An interrupted stream triggers recovery. Check these fields under `status.performance`.

| Field | Meaning |
|---|---|
| `capture_request` | Saved source preference, including `auto` |
| `capture_resolutions` | Bounded sizes advertised by VDO across supported formats |
| `capture_note` | Active pixel format and any fallback or rejected rate change |
| `preview_width`, `preview_height` | Dimensions of the synchronized analysis JPEG |
| `target_fps`, `requested_fps` | Last applied stream target and user ceiling |
| `skipped_capture_frames` | Superseded pending frames since the application started |
| `tile_passes`, `excluded_faces` | Additional regional passes and excluded candidate detections in this frame |
| `motion_paused` | Whether a scene change temporarily suspended analysis |

## Tune processing speed

The user ceiling is 1–30 analysis frames per second. Adaptive profiles sample complete processing time, including conversion, detection, CPU recognition, preview encoding and publication. A window covers 4–30 processed frames. The controller lowers the target when the frame budget is exceeded or more than one pending frame is lost per ten processed frames. It raises the target gradually when a window completes without drops and has spare time. The percentages below are **policy targets** for how much of each frame interval the application may spend processing. They do not measure processor utilization.

| Profile | Initial target, subject to ceiling | Frame interval budget | Additional behavior |
|---|---:|---:|---|
| Eco | 5 FPS | 55% | Capped at 5 FPS |
| Balanced | 5 FPS | 75% | Default |
| Performance | 10 FPS | 96% | Increases by up to 3 FPS per window |
| Quality | 5 FPS | 82% | Enables the rotating regional detector pass |
| Custom | Configured rate | Fixed request | No adaptive adjustment |

Compare `status.fps` with `status.performance.target_fps` for actual throughput. The [VDO stream API](https://developer.axis.com/acap/api/src/api/vdostream/html/vdo-stream_8h.html) can reject an update. In this case the application retains the last accepted target and reports the refusal. Verify `status.acceleration.state` and `detector_backend` after real frames arrive. A validated Larod model must complete inference before the application reports DLPU detection. SFace runs on the CPU to retain the existing gallery format.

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

Host tests exercise camera-independent selection, rate control, geometry, quality and synthetic 4K JPEG crops. Real throughput, platform limits and recognition accuracy must be measured on the target device.
