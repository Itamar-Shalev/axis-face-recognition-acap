# Face Recognition Lab 0.4.0

**Device-validation build · 16 December 2026 · aarch64 · AXIS OS 13.0.114 through 13.x**

## Before installation

1. Export a private gallery backup and record current settings and event destinations. Keep the signed 0.3.0 package and its backup together.
2. Check the package digest. Submit the unsigned EAP to AXIS for a new signature before normal installation. A signed file has a different digest.
3. Upgrade the existing app using **Apps → Add app**. Uninstallation can erase private data. Open over HTTPS, refresh cached assets, and verify the version, people, references, groups and destinations before enabling downstream actions.
4. Start with **Balanced**, **Auto** detector, **Auto** face source. Verify both video paths under normal camera load.

## What to check

| Feature | Acceptance evidence |
| --- | --- |
| UHD video | The native player reports decoded 3840 × 2160 on a compatible camera and browser. Try a smaller size on a limited connection. |
| UHD face source | The VDO dimensions reported by Diagnostics are 3840 × 2160 on a compatible camera. Open a saved JPEG and check its actual dimensions. Crops retain native detail up to the configured edge and byte limits. |
| Processing | Save a Diagnostics report under each profile for the same scene. Check the actual backend, throughput, skipped frames, CPU, memory and latency. SFace runs on CPU. |
| Recognition | Use separate, consented test observations for enrolled and unregistered people. Check ambiguous and low-quality cases, duplicate suppression, expiration and false accept/reject counts. Review labels do not retrain the model. |
| Privacy | Verify that disabled capture and event history stop new saves. The screen privacy control masks this tab only. Check existing history and integration outputs separately. |
| Gallery | Restore a private test backup on a spare device. Review the dry run before confirming merge or replacement. Secure the passphrase separately. |
| Events | Test camera rules, MQTT subscriber receipt, HTTPS delivery and deduplication with the [Node-RED receiver](face-lab.json). Use a non-production destination first. |

## Limits and recovery

The analysis JPEG preview is limited to a 1280-pixel long edge. Its synchronized boxes describe that exact frame. The native live player has independent resolution and timing. Synchronized preview size does not limit saved crop resolution. The motion guard uses image change and has no PTZ preset knowledge.

Profile limits are 1,000 people, 20 references per person and 2,000 total embeddings. The serialized backup budget can be reached earlier. New metadata and larger crops may exceed old software limits. Preserve the original 0.3.0 backup for rollback. Avoid opening a large 0.4.0 database in an older build.

History uses internal app storage. The application does not implement liveness checks, automatic SD/NAS migration or vendor-specific VMS plug-ins. Camera-specific DLPU compilation, real-world error rates, sustained thermal behavior, 24/72-hour operation and end-to-end site integrations remain to be verified. The application is intended for review by a human operator.

[English guide](GUI_GUIDE.md) · [עברית](QUICKSTART_HE.md) · [Build and signing](DISTRIBUTION.md) · [Test record](VALIDATION.md)
