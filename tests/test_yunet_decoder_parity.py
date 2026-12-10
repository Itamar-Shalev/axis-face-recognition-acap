"""Differential postprocessing test against OpenCV's own NMS implementation.

Uses synthetic output tensors and a public smoke tensor *description*, never a
face image or a claimed accurate quantized model. Conversion is not required.
"""
import copy
import importlib.util
import json
import math
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

try:
    import cv2
    import numpy as np
except ImportError:
    cv2 = None

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("yunet_contract", ROOT / "tools/artpec9/runtime_contract.py")
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


@unittest.skipUnless(cv2 is not None and shutil.which("g++"), "OpenCV, NumPy and g++ are required for differential checks")
class YunetDecoderParityTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory(prefix="yunet-decoder-parity-")
        cls.binary = Path(cls.directory.name) / "decoder"
        subprocess.run(["g++", "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "app"),
                        str(ROOT / "tests/yunet_decoder_fixture.cpp"), "-o", str(cls.binary)], check=True)
        report = json.loads((ROOT / "tools/artpec9/host_smoke_report.json").read_text())["models"]["yunet"]
        cls.contract = MODULE.build_yunet_runtime_contract(report)

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def compare(self, width, height, unsigned=False):
        contract = copy.deepcopy(self.contract)
        rng = np.random.default_rng(width + height)
        tensors, outputs = {}, []
        for tensor in contract["outputs"]:
            dtype = np.uint8 if unsigned else np.int8
            if unsigned:
                tensor["dtype"] = "uint8"
                tensor["zero_point"] += 128
            data = np.full(tensor["shape"], tensor["zero_point"], dtype=dtype)
            tensors[tensor["semantic"]] = (tensor, data)
            outputs.append(data)

        def write(semantic, index, values):
            descriptor, data = tensors[semantic]
            low, high = (0, 255) if unsigned else (-128, 127)
            data[0, index] = np.clip(np.rint(np.asarray(values) / descriptor["scale"] + descriptor["zero_point"]), low, high)

        # Include all three strides, conflicting boxes, negative offsets,
        # variable sizes, score ordering, and points in letterboxed padding.
        for stride in (8, 16, 32):
            for _ in range(60):
                x = int(rng.integers(2, 640 // stride - 2))
                y = int(rng.integers(2, 384 // stride - 2))
                index = y * (640 // stride) + x
                write(f"cls_{stride}", index, rng.uniform(.65, 1))
                write(f"obj_{stride}", index, rng.uniform(.65, 1))
                write(f"bbox_{stride}", index, [rng.uniform(-.5, .5), rng.uniform(-.5, .5), rng.uniform(.3, 2), rng.uniform(.3, 2)])
                write(f"kps_{stride}", index, rng.uniform(-.5, .5, 10))

        scale = min(640 / width, 384 / height)
        rw = max(1, math.floor(width * scale + .5))
        rh = max(1, math.floor(height * scale + .5))
        candidates = []
        for stride in (8, 16, 32):
            def real(head):
                desc, data = tensors[f"{head}_{stride}"]
                return ((data.astype(np.float32) - desc["zero_point"]) * np.float32(desc["scale"]))[0]
            cls, obj, box, kps = (real(k) for k in ("cls", "obj", "bbox", "kps"))
            score = np.sqrt(np.clip(cls[:, 0], 0, 1) * np.clip(obj[:, 0], 0, 1))
            for index in np.flatnonzero(score >= .7):
                x, y = int(index) % (640 // stride), int(index) // (640 // stride)
                cx, cy = (np.float32(x) + box[index, 0]) * stride, (np.float32(y) + box[index, 1]) * stride
                bw, bh = np.exp(box[index, 2:4]) * stride
                points = kps[index].reshape(5, 2) * stride + np.array([x * stride, y * stride], dtype=np.float32)
                if not 0 <= cx < rw or not 0 <= cy < rh or not 1 <= bw <= 2560 or not 1 <= bh <= 1536:
                    continue
                if not np.all((points[:, 0] >= 0) & (points[:, 0] < rw) & (points[:, 1] >= 0) & (points[:, 1] < rh)):
                    continue
                candidates.append([float(cx - bw / 2), float(cy - bh / 2), float(bw), float(bh),
                                   *points.flatten().tolist(), float(score[index])])
        self.assertGreater(len(candidates), 5, "fixture must exercise nontrivial NMS")
        boxes = [[int(value) for value in face[:4]] for face in candidates]
        keep = cv2.dnn.NMSBoxes(boxes, [face[14] for face in candidates], .7, .3, top_k=35)
        expected = np.asarray([candidates[int(index)] for index in np.asarray(keep).flatten()], dtype=np.float32)
        expected[:, :14:2] *= np.float32(width / rw)
        expected[:, 1:14:2] *= np.float32(height / rh)
        body = {"contract": contract, "outputs": [a.view(np.uint8).flatten().tolist() for a in outputs],
                "width": width, "height": height, "score": .7, "nms": .3, "top_k": 35}
        result = subprocess.run([str(self.binary)], input=json.dumps(body), text=True, capture_output=True, check=True)
        actual = np.asarray(json.loads(result.stdout), dtype=np.float32)
        self.assertEqual(actual.shape, expected.shape)
        np.testing.assert_allclose(actual, expected, rtol=3e-6, atol=.0003)

    def test_landscape_int8(self):
        self.compare(1280, 720)

    def test_portrait_int8(self):
        self.compare(1080, 1920)

    def test_odd_dimensions_roundtrip(self):
        self.compare(1279, 721)

    def test_unsigned_output_tensors(self):
        self.compare(1920, 1080, unsigned=True)


if __name__ == "__main__":
    unittest.main()
