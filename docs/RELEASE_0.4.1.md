# Face Recognition Lab 0.4.1 · UHD analysis and capture focus

**17 December 2026 · aarch64 · unsigned candidate for AXIS signing**

[Signed 0.4.0 release](https://github.com/Itamar-Shalev/axis-face-recognition-acap/releases/tag/v0.4.0) · [Performance issue #6](https://github.com/Itamar-Shalev/axis-face-recognition-acap/issues/6) · [מדריך בעברית](QUICKSTART_HE.md)

## What changed

The signed 0.4.0 field run processed 416 frames in 60.02 seconds at 3840 × 2160. Analysis averaged **6.93 FPS**. The independent H.264 player displayed about 25 FPS. A separate frame spent 41.6 ms encoding a preview, even though the DLPU job took just 4.9 ms. These readings motivated the following changes.

| Change | How to check it |
| --- | --- |
| Synchronized JPEGs are encoded on demand. | Leave all synchronized viewers and zone editors closed for more than three seconds. Check Diagnostics while using smooth video. Open **Analyzed frames + boxes** to check image and box synchronization after warm-up. |
| UHD NV12 uses selective pixel conversion when eligible. | With the DLPU active and no tile, motion-guard or synchronized preview pass, look for selective conversion. Compare the original VDO dimensions, source time and detector time. CPU fallback and full-image consumers retain full conversion. |
| Balanced and Max performance adapt faster to measured headroom. | Compare the requested ceiling, active target and actual processed frames. VDO, lighting, other applications and the number of faces can limit throughput. |
| The app measures focus separately from the older sharpness score. | New eligible images receive a 0–100 focus value. The default minimum is **55**. Increase it in small steps if too many soft photos remain. Lower it for missed captures. Zero disables the extra cutoff. Historical photos keep their original values. |
| Only improving candidates trigger crop compression. | A stable window favors focus (70%) and overall quality (30%). The selected original crop, measurements and embedding travel together. Review low-focus rejections, encodes and saved images separately. |
| Saving settings now submits the enabled fields. | Change one value, save, reload, then check it again. The API rejects empty settings updates. Review any values previously changed in 0.4.0. |

The focus filter also checks uploaded reference photos. Live comparisons keep their existing thresholds. Filtering may reduce the number of stored photos. It cannot recover detail already lost to motion or insufficient light. SFace still runs on the CPU.

## Install and compare

1. Check the [package inventory and test record](VALIDATION.md). Obtain a fresh AXIS signature for normal installation. The previous signature covers only 0.4.0.
2. Export an encrypted gallery backup over HTTPS. Record gallery and reference counts and relevant settings separately. Upgrade the existing app in place, keeping the same vendor and application name. Uninstalling risks loss of local data.
3. Open the updated app, hard-refresh, verify **0.4.1** and check people, groups, references, retention settings, zones and integrations.
4. Reproduce the baseline with **Balanced**, 15 FPS requested, four threads, tiling off, the same gallery and the same UHD source. Keep Diagnostics visible for a 60-second run, then export JSON. Repeat with **Max performance**. Compare equivalent runs with no face, a still subject and movement.
5. Inspect newly saved originals at actual size. Compare useful images per encounter, missed captures, duplicate suppression, CPU, memory, p95 and analyzed FPS. Keep identifiable images, device addresses and gallery files private.

For API consumers, [the preview protocol](CAMERA_PIPELINE.md#synchronized-preview-clients) now binds JPEGs to `status.preview.frame_seq`. Update calibration clients and custom viewers before relying on exact frame synchronization. Existing [AXIS and Node-RED integrations](EVENTS.md) keep their event format.

**Hardware results for 0.4.1 remain pending.** The [paired benchmark](CAMERA_PIPELINE.md#compare-two-runs) and [acceptance checklist](CAMERA_PIPELINE.md#hardware-acceptance-checklist) describe the remaining work.
