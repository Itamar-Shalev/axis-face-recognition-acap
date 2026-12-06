# Public model cache

Run `python scripts/fetch_model.py` from the repository root to download the
checksum-pinned OpenCV YuNet and SFace models. Model binaries are ignored by Git.

| Model | Purpose | Size | License |
| --- | --- | ---: | --- |
| `face_detection_yunet_2023mar.onnx` | Face boxes and landmarks | 232,589 bytes | MIT |
| `face_recognition_sface_2021dec.onnx` | Face embeddings | 38,696,353 bytes | Apache-2.0 |

The exact source commit, byte counts, and SHA-256 hashes are recorded in
[`scripts/fetch_model.py`](../scripts/fetch_model.py). Existing files are checked
again before use. A Git LFS pointer is not a model file and is rejected.

Upstream: [OpenCV Zoo](https://github.com/opencv/opencv_zoo).
License texts: [`app/licenses`](../app/licenses/).

These models run through OpenCV DNN on the CPU in this version. The ONNX files
are not asserted to be compatible with the ARTPEC-9 DLPU.
