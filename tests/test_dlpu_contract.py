"""Host metadata checks need no TensorFlow or private calibration images."""
import copy
import importlib.util
from pathlib import Path
import unittest

_ROOT = Path(__file__).resolve().parents[1]
_SPEC = importlib.util.spec_from_file_location("dlpu_runtime_contract", _ROOT / "tools/artpec9/runtime_contract.py")
_MODULE = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(_MODULE)


def report():
    # Actual converter reports deliberately use TFLite port order, which is
    # different from signature-name order and graph tensor-index order.
    semantics = ["bbox_16", "cls_16", "cls_8", "kps_32", "obj_8", "obj_32",
                 "kps_16", "cls_32", "obj_16", "kps_8", "bbox_32", "bbox_8"]
    result = {
        "source_sha256": _MODULE.YUNET_SOURCE_SHA256,
        "candidate_sha256": "a" * 64,
        "status": "candidate_needs_device_and_accuracy_validation",
        "calibration_count": 100,
        "host_int8_inference_verified": True,
        "constant_shape_rewrite_host_output_exact_match": True,
        "float_translation_max_relative_error": 0.00002,
        "unquantized_float_tensor_count": 0,
        "inputs": [{"name": "image", "tensor_index": 0, "shape": [1, 384, 640, 3],
                    "dtype": "<class 'numpy.int8'>", "quantization": [1.0, -128]}],
        "outputs": [], "output_semantics": {},
    }
    for port, semantic in enumerate(semantics):
        head, stride = semantic.split("_")
        stride = int(stride)
        channels = {"cls": 1, "obj": 1, "bbox": 4, "kps": 10}[head]
        value = {"name": f"PartitionedCall:{port}", "tensor_index": 200 - port,
                 "shape": [1, (384 // stride) * (640 // stride), channels],
                 "dtype": "<class 'numpy.int8'>", "quantization": [.125, 0]}
        result["outputs"].append(value)
        result["output_semantics"][semantic] = copy.deepcopy(value)
    return result


class DlpuContractTest(unittest.TestCase):
    def test_binds_signature_names_by_graph_index_and_keeps_port_order(self):
        c = _MODULE.build_yunet_runtime_contract(report())
        self.assertEqual(c["outputs"][0]["semantic"], "bbox_16")
        self.assertEqual(c["outputs"][0]["port"], 0)
        self.assertEqual(c["outputs"][0]["tensor_index"], 200)
        self.assertEqual(c["outputs"][-1]["semantic"], "bbox_8")
        self.assertEqual(c["outputs"][-1]["port"], 11)
        self.assertEqual(c["preprocessing"]["color_order"], "BGR")
        self.assertEqual(c["input"]["dtype"], "int8")

    def test_host_conversion_cannot_claim_device_or_accuracy(self):
        r = report()
        r["device_load_verified"] = r["recognition_accuracy_verified"] = True
        c = _MODULE.build_yunet_runtime_contract(r)
        self.assertFalse(c["validation"]["device_load_verified"])
        self.assertFalse(c["validation"]["accuracy_verified"])

    def test_marks_synthetic_data_diagnostic_only(self):
        r = report()
        r["status"] = "synthetic_compile_smoke_only"
        r["calibration_count"] = 8
        c = _MODULE.build_yunet_runtime_contract(r)
        self.assertEqual(c["calibration"], {"kind": "synthetic_smoke", "count": 8})

    def test_rejects_invalid_input_evidence(self):
        mutations = [
            ("source_sha256", "b" * 64), ("candidate_sha256", "not-a-hash"),
            ("status", "ready"), ("calibration_count", 99), ("calibration_count", True),
            ("host_int8_inference_verified", False), ("constant_shape_rewrite_host_output_exact_match", False),
            ("float_translation_max_relative_error", .001), ("float_translation_max_relative_error", float("nan")),
            ("unquantized_float_tensor_count", 1),
        ]
        for key, value in mutations:
            with self.subTest(key=key, value=value):
                r = report()
                r[key] = value
                with self.assertRaises(ValueError):
                    _MODULE.build_yunet_runtime_contract(r)

    def test_rejects_port_signature_mismatch(self):
        r = report()
        r["output_semantics"]["bbox_16"]["quantization"] = [.25, 0]
        with self.assertRaisesRegex(ValueError, "disagree"):
            _MODULE.build_yunet_runtime_contract(r)

    def test_rejects_duplicate_semantic_binding(self):
        r = report()
        r["output_semantics"]["bbox_8"]["tensor_index"] = 200
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            _MODULE.build_yunet_runtime_contract(r)

    def test_rejects_duplicate_port_binding(self):
        r = report()
        r["outputs"][1] = copy.deepcopy(r["outputs"][0])
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            _MODULE.build_yunet_runtime_contract(r)

    def test_rejects_nonquantized_and_wrong_shapes(self):
        for key, value in [("dtype", "float32"), ("shape", [1, 3, 384, 640]),
                           ("quantization", [0, 0]), ("quantization", [.25, 999]),
                           ("quantization", [.25, 0, 12]), ("tensor_index", 1.5)]:
            with self.subTest(key=key, value=value):
                r = report()
                r["inputs"][0][key] = value
                with self.assertRaises(ValueError):
                    _MODULE.build_yunet_runtime_contract(r)

    def test_rejects_head_shape_even_when_report_agrees(self):
        r = report()
        r["outputs"][0]["shape"][-1] = 10
        r["output_semantics"]["bbox_16"]["shape"][-1] = 10
        with self.assertRaisesRegex(ValueError, "semantic"):
            _MODULE.build_yunet_runtime_contract(r)


if __name__ == "__main__":
    unittest.main()
