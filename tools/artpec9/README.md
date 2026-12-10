# ARTPEC-9 model preparation for 0.3.0 development

`prepare_models.py` converts the checksum-pinned public ONNX models and runs host
parity/inference checks. YuNet also emits the versioned `yunet_runtime.json`
contract consumed by the application's real `a9-dlpu-tflite` detector path.
SFace conversion remains an experiment; the installed recognizer stays on the CPU.

Use a separate Linux CPython 3.12 environment with `requirements.txt`. Collect
100–200 representative full-scene camera images locally, then run:

```bash
.venv-artpec9/bin/python tools/artpec9/prepare_models.py \
  --kind yunet --model models/face_detection_yunet_2023mar.onnx \
  --calibration-dir private/calibration-scenes \
  --output private/dlpu-candidate/yunet
```

Pass that output directory to `scripts/build.py --dlpu-candidate-dir`. The default
CI build has no candidate and uses CPU fallback. Synthetic smoke artifacts are
rejected by normal runtime and candidate packaging. A successful conversion
still leaves camera compilation, held-out detection/landmark quality and
performance unverified.

See [the acceleration guide](../../docs/ARTPEC9_ACCELERATION.md) for the private
Windows collector, Linux setup, signing, measurement and historical host results.
Keep calibration images, generated candidates and biometric templates outside
published Git files; only model/contract assets enter a candidate EAP.
