"""Pure-Python export of the exact YuNet tensor contract consumed by the ACAP.

This module deliberately has no TensorFlow dependency, allowing the packaging
checks to validate metadata without loading a conversion runtime. A report is
evidence of host checks only; it cannot assert camera support or face accuracy.
"""
import math
import re

YUNET_SOURCE_SHA256 = "8f2383e4dd3cfbb4553ea8718107fc0423210dc964f9f4280604804ed2552fa4"
WIDTH, HEIGHT = 640, 384


def _integer(value, low, high):
    if type(value) is not int or not low <= value <= high:
        raise ValueError("Invalid tensor contract integer")
    return value


def _number(value, low, high):
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value) or not low <= value <= high:
        raise ValueError("Invalid tensor contract number")
    return value


def _sha(value):
    if not isinstance(value, str) or re.fullmatch(r"[0-9a-f]{64}", value) is None:
        raise ValueError("Invalid SHA-256")
    return value


def build_yunet_runtime_contract(report):
    if report["source_sha256"] != YUNET_SOURCE_SHA256:
        raise ValueError("Unsupported source model")
    statuses = {"synthetic_compile_smoke_only", "candidate_needs_device_and_accuracy_validation"}
    if report["status"] not in statuses:
        raise ValueError("Unknown candidate status")
    synthetic = report["status"] == "synthetic_compile_smoke_only"
    count = _integer(report["calibration_count"], 1 if synthetic else 100, 10000)
    if report["host_int8_inference_verified"] is not True or report["constant_shape_rewrite_host_output_exact_match"] is not True:
        raise ValueError("Host inference and graph parity checks must pass")
    error = _number(report["float_translation_max_relative_error"], 0, 5e-4)
    if report["unquantized_float_tensor_count"] != 0:
        raise ValueError("Unquantized float tensors are not supported")
    if len(report["inputs"]) != 1 or len(report["outputs"]) != 12:
        raise ValueError("Expected one input and 12 output tensors")
    seen_indices, seen_names = set(), set()

    def tensor(value, port):
        dtype = {"<class 'numpy.int8'>": "int8", "<class 'numpy.uint8'>": "uint8",
                 "int8": "int8", "uint8": "uint8"}.get(value["dtype"])
        if dtype is None:
            raise ValueError("Unsupported tensor element type")
        index = _integer(value["tensor_index"], 0, 65535)
        name = value["name"]
        if not isinstance(name, str) or not 1 <= len(name) <= 256 or any(ord(x) < 32 or ord(x) > 126 for x in name):
            raise ValueError("Invalid tensor name")
        if index in seen_indices or name in seen_names:
            raise ValueError("Duplicate tensor binding")
        seen_indices.add(index)
        seen_names.add(name)
        shape = [_integer(d, 1, WIDTH * HEIGHT * 3) for d in value["shape"]]
        if len(shape) not in (3, 4) or math.prod(shape) > WIDTH * HEIGHT * 3:
            raise ValueError("Invalid tensor shape")
        if len(value["quantization"]) != 2:
            raise ValueError("Only per-tensor quantization is supported")
        scale = _number(value["quantization"][0], 1e-12, 1024)
        zero = _integer(value["quantization"][1], -128 if dtype == "int8" else 0, 127 if dtype == "int8" else 255)
        return {"port": port, "tensor_index": index, "name": name, "shape": shape,
                "dtype": dtype, "scale": scale, "zero_point": zero}

    input_tensor = tensor(report["inputs"][0], 0)
    if input_tensor["shape"] != [1, HEIGHT, WIDTH, 3]:
        raise ValueError("YuNet input must be 640 x 384 NHWC")
    semantics = report["output_semantics"]
    expected = {f"{head}_{stride}" for head in ("cls", "obj", "bbox", "kps") for stride in (8, 16, 32)}
    if set(semantics) != expected:
        raise ValueError("Missing or unknown output semantic")
    by_index = {}
    for semantic, descriptor in semantics.items():
        index = descriptor["tensor_index"]
        if index in by_index:
            raise ValueError("Duplicate semantic tensor index")
        by_index[index] = semantic
    output_tensors = []
    for port, value in enumerate(report["outputs"]):
        output = tensor(value, port)
        semantic = by_index.get(output["tensor_index"])
        if semantic is None or semantics[semantic] != value:
            raise ValueError("Output port and signature descriptor disagree")
        head, stride = semantic.split("_")
        stride = int(stride)
        channels = {"cls": 1, "obj": 1, "bbox": 4, "kps": 10}[head]
        if output["shape"] != [1, (HEIGHT // stride) * (WIDTH // stride), channels]:
            raise ValueError("Output tensor shape does not match semantic")
        output["semantic"] = semantic
        output_tensors.append(output)
    return {
        "schema_version": 1,
        "kind": "yunet",
        "backend": "a9-dlpu-tflite",
        "model_sha256": _sha(report["candidate_sha256"]),
        "source_sha256": YUNET_SOURCE_SHA256,
        "preprocessing": {"layout": "NHWC", "color_order": "BGR", "resize": "fit_top_left",
                          "interpolation": "linear", "pad_value": 0, "normalization": "none"},
        "calibration": {"kind": "synthetic_smoke" if synthetic else "representative_images", "count": count},
        "input": input_tensor,
        "outputs": output_tensors,
        "validation": {
            "host_int8_inference_verified": True,
            "constant_shape_rewrite_exact": True,
            "float_translation_max_relative_error": error,
            "device_load_verified": False,
            "accuracy_verified": False,
        },
    }
