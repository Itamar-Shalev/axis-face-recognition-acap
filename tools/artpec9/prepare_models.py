#!/usr/bin/env python3
"""Local conversion experiment for the project's exact pinned OpenCV models.

Outputs are candidate TFLite models, never an assertion of ARTPEC-9 support.
Synthetic calibration is only a toolchain/compiler smoke test, not a release.
This script performs no network operations and does not upload input images.
"""
import argparse
import copy
import collections
import hashlib
import json
import math
import os
from pathlib import Path

from runtime_contract import build_yunet_runtime_contract

os.environ.setdefault("TF_CPP_MIN_LOG_LEVEL", "2")
os.environ.setdefault("TF_NUM_INTRAOP_THREADS", "2")
os.environ.setdefault("TF_NUM_INTEROP_THREADS", "1")
import numpy as np
import onnx
import onnxruntime as ort
import tensorflow as tf

HASHES = {
    "yunet": "8f2383e4dd3cfbb4553ea8718107fc0423210dc964f9f4280604804ed2552fa4",
    "sface": "0ba9fbfa01b5270c96627c4ef784da859931e02f04419c829e83484087c34e79",
}


def build_module(model, kind, hw):
    """Known-model translation; preserve ONNX padding and flatten ordering."""
    weights = {v.name: onnx.numpy_helper.to_array(v) for v in model.graph.initializer}
    input_name = next(v.name for v in model.graph.input if v.name not in weights)
    nodes = list(model.graph.node)
    output_names = [v.name for v in model.graph.output]

    class Module(tf.Module):
        @tf.function(input_signature=[tf.TensorSpec((1, hw[0], hw[1], 3), tf.float32, name="image")])
        def infer(self, image):
            values = {input_name: image}
            for n in nodes:
                attrs = {a.name: onnx.helper.get_attribute_value(a) for a in n.attribute}
                x = values.get(n.input[0])
                if n.op_type == "Conv":
                    w = weights[n.input[1]]
                    group = attrs.get("group", 1)
                    strides = attrs.get("strides", [1, 1])
                    dilations = attrs.get("dilations", [1, 1])
                    pads = attrs.get("pads", [0, 0, 0, 0])
                    if any(pads):
                        x = tf.pad(x, [[0, 0], [pads[0], pads[2]], [pads[1], pads[3]], [0, 0]])
                    if group == 1:
                        y = tf.nn.conv2d(x, tf.constant(w.transpose(2, 3, 1, 0)),
                                         strides=[1, *strides, 1], padding="VALID",
                                         dilations=[1, *dilations, 1])
                    elif group == w.shape[0] and w.shape[1] == 1:
                        y = tf.nn.depthwise_conv2d(x, tf.constant(w.transpose(2, 3, 0, 1)),
                                                  strides=[1, *strides, 1], padding="VALID",
                                                  dilations=dilations)
                    else:
                        raise ValueError(f"Unsupported grouped convolution {n.name}")
                    if len(n.input) > 2:
                        y = tf.nn.bias_add(y, tf.constant(weights[n.input[2]]))
                elif n.op_type == "BatchNormalization":
                    gamma, beta, mean, var = [weights[t] for t in n.input[1:5]]
                    if kind == "sface" and n.name == "bn1":
                        # Fold this affine transform through Flatten into FC.
                        y = x
                    else:
                        y = tf.nn.batch_normalization(x, mean, var, beta, gamma, attrs.get("epsilon", 1e-5))
                elif n.op_type == "Relu":
                    y = tf.nn.relu(x)
                elif n.op_type == "PRelu":
                    # Exact learned per-channel slopes, including negative ones.
                    # Do not replace these with one LeakyReLU alpha.
                    alpha = weights[n.input[1]].reshape(1, 1, 1, -1)
                    positive = tf.nn.relu(x)
                    negative = tf.nn.relu(tf.multiply(x, tf.constant(-np.ones_like(alpha))))
                    y = tf.add(positive, tf.multiply(negative, tf.constant(-alpha)))
                elif n.op_type == "MaxPool":
                    if any(attrs.get("pads", [0, 0, 0, 0])):
                        raise ValueError("Padded pooling not used by pinned model")
                    y = tf.nn.max_pool2d(x, attrs["kernel_shape"], attrs["strides"], "VALID")
                elif n.op_type == "Resize":
                    scales = weights[n.input[2]]
                    if attrs.get("mode") != b"nearest" or attrs.get("coordinate_transformation_mode") != b"asymmetric":
                        raise ValueError("Unexpected resize contract")
                    size = [int(x.shape[1] * scales[2]), int(x.shape[2] * scales[3])]
                    y = tf.raw_ops.ResizeNearestNeighbor(images=x, size=size,
                                                         align_corners=False, half_pixel_centers=False)
                elif n.op_type == "Add":
                    y = tf.add(x, values[n.input[1]])
                elif n.op_type == "Sub":
                    if kind != "sface" or float(weights[n.input[1]][0]) != 127.5:
                        raise ValueError("Unexpected input normalization")
                    # The camera performs this normalization before quantization.
                    # SUB is not in AXIS's published ARTPEC-9 operator table.
                    y = x
                elif n.op_type == "Mul":
                    if kind != "sface" or float(weights[n.input[1]][0]) != 1 / 128:
                        raise ValueError("Unexpected input normalization")
                    y = x
                elif n.op_type == "Transpose":
                    # YuNet tails convert original NCHW to NHWC. Already NHWC here.
                    if attrs.get("perm") != [0, 2, 3, 1]:
                        raise ValueError("Unexpected transpose")
                    y = x
                elif n.op_type == "Reshape":
                    y = tf.reshape(x, [1, -1, int(x.shape[-1])])
                elif n.op_type == "Sigmoid":
                    y = tf.math.sigmoid(x)
                elif n.op_type == "Dropout":
                    y = x
                elif n.op_type == "Flatten":
                    # Keep NHWC data flat and reorder FC weights below to avoid
                    # a full feature-map transpose at runtime.
                    y = tf.reshape(x, [1, -1])
                elif n.op_type == "Gemm":
                    if attrs.get("transA", 0) != 0 or attrs.get("transB", 0) != 1:
                        raise ValueError("Unexpected FC contract")
                    w = weights[n.input[1]]
                    if kind != "sface" or w.shape != (128, 50176):
                        raise ValueError("Unexpected SFace FC shape")
                    bn = next(b for b in nodes if b.name == "bn1")
                    bn_attrs = {t.name: onnx.helper.get_attribute_value(t) for t in bn.attribute}
                    gamma, beta, mean, var = [weights[t] for t in bn.input[1:5]]
                    scale = gamma / np.sqrt(var + bn_attrs.get("epsilon", 1e-5))
                    shift = beta - mean * scale
                    original_w = w.reshape(128, 1024, 7, 7)
                    fc_bias = weights[n.input[2]] + np.einsum("ochw,c->o", original_w, shift)
                    folded_w = original_w * scale.reshape(1, 1024, 1, 1)
                    w_nhwc = folded_w.transpose(2, 3, 1, 0).reshape(50176, 128)
                    y = tf.matmul(x, tf.constant(w_nhwc)) * attrs.get("alpha", 1.0)
                    y = y + tf.constant(fc_bias) * attrs.get("beta", 1.0)
                else:
                    raise ValueError(f"Unsupported operation {n.op_type}")
                values[n.output[0]] = y
            return {name: tf.identity(values[name], name=name) for name in output_names}
    return Module(), input_name, output_names


def synthetic_inputs(hw, count=8):
    rng = np.random.default_rng(12345)
    for _ in range(count):
        yield rng.uniform(0, 255, (1, hw[0], hw[1], 3)).astype(np.float32)


def expand_mul_constants(tflite):
    """Preserve quantized values but make MUL constants explicit1x1x1xC.

    TFLite optimization collapses repeated channel constants to scalars. The
    ARTPEC-9 published MUL contract is narrower, so restore the broadcast shape.
    This does not establish device-compiler support; the on-device probe does.
    """
    import flatbuffers
    from tensorflow.lite.python import schema_py_generated as schema
    model = schema.ModelT.InitFromObj(schema.Model.GetRootAsModel(tflite, 0))
    graph = model.subgraphs[0]
    replacements = {}
    for op in graph.operators:
        if model.operatorCodes[op.opcodeIndex].builtinCode != schema.BuiltinOperator.MUL:
            continue
        op.inputs = np.array(op.inputs, copy=True)
        for slot in (0, 1):
            index = int(op.inputs[slot])
            tensor = graph.tensors[index]
            data = model.buffers[tensor.buffer].data
            if data is None or len(data) == 0:
                continue
            variable = graph.tensors[int(op.inputs[1 - slot])]
            if len(variable.shape) != 4:
                raise ValueError("Unexpected non-4D variable MUL input")
            channels = int(variable.shape[3])
            if tuple(tensor.shape) == (1, 1, 1, channels):
                continue
            if tensor.type != schema.TensorType.INT8:
                raise ValueError("Expected int8 constant in quantized MUL")
            if len(data) not in (1, channels):
                raise ValueError("Unexpected constant MUL shape")
            key = (index, channels)
            if key not in replacements:
                constant = copy.deepcopy(tensor)
                constant.name = tensor.name + f"_channels_{channels}".encode()
                constant.shape = np.array([1, 1, 1, channels], dtype=np.int32)
                constant.shapeSignature = constant.shape.copy()
                buffer = schema.BufferT()
                buffer.data = np.repeat(data, channels) if len(data) == 1 else data.copy()
                constant.buffer = len(model.buffers)
                model.buffers.append(buffer)
                replacements[key] = len(graph.tensors)
                graph.tensors.append(constant)
            op.inputs[slot] = replacements[key]
    builder = flatbuffers.Builder(1024)
    builder.Finish(model.Pack(builder), file_identifier=b"TFL3")
    return bytes(builder.Output()), len(replacements)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--model", type=Path, required=True)
    p.add_argument("--kind", choices=HASHES, required=True)
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--synthetic-calibration-smoke-only", action="store_true")
    p.add_argument("--calibration-dir", type=Path)
    a = p.parse_args()
    sha = hashlib.sha256(a.model.read_bytes()).hexdigest()
    if sha != HASHES[a.kind]:
        p.error("This probe only supports the exact pinned source model")
    if bool(a.calibration_dir) == a.synthetic_calibration_smoke_only:
        p.error("Choose a local calibration directory OR synthetic smoke-test input")
    hw = (384, 640) if a.kind == "yunet" else (112, 112)
    model = onnx.load(a.model)
    if a.kind == "yunet":
        model.graph.input[0].type.tensor_type.shape.dim[2].dim_value = hw[0]
        model.graph.input[0].type.tensor_type.shape.dim[3].dim_value = hw[1]
        for output in model.graph.output:
            stride = int(output.name.rsplit("_", 1)[1])
            output.type.tensor_type.shape.dim[1].dim_value = (hw[0] // stride) * (hw[1] // stride)
    module, name, outputs = build_module(model, a.kind, hw)
    concrete = module.infer.get_concrete_function()
    session_options = ort.SessionOptions()
    session_options.intra_op_num_threads = 2
    session_options.inter_op_num_threads = 1
    session_options.log_severity_level = 3
    session = ort.InferenceSession(model.SerializeToString(), session_options, providers=["CPUExecutionProvider"])
    max_error = 0.0
    max_rel_error = 0.0
    for data in synthetic_inputs(hw, 3):
        expected = dict(zip(outputs, session.run(outputs, {name: data.transpose(0, 3, 1, 2)})))
        actual = module.infer((data - 127.5) / 128 if a.kind == "sface" else data)
        for key in outputs:
            e = expected[key]
            v = actual[key].numpy()
            error = float(np.max(np.abs(e - v)))
            relative = error / max(float(np.max(np.abs(e))), 1e-8)
            max_error = max(max_error, error)
            max_rel_error = max(max_rel_error, relative)
            if relative > 5e-4:
                raise RuntimeError(f"Float translation parity failed {key}: {error=} {relative=}")
    print(f"Float parity versus original ONNX: max_abs={max_error:.8g}, max_relative={max_rel_error:.8g}", flush=True)

    files = []
    if a.calibration_dir:
        files = sorted(x for x in a.calibration_dir.rglob("*") if x.suffix.lower() in {".jpg", ".jpeg", ".png", ".bmp"})
        if not 100 <= len(files) <= 10000:
            p.error("Supply 100–10000 varied local calibration samples; SFace requires aligned112x112 face crops")
        if len({hashlib.sha256(path.read_bytes()).digest() for path in files}) < 100:
            p.error("Supply at least 100 distinct calibration files, not renamed duplicates")
    def representative():
        if a.synthetic_calibration_smoke_only:
            for data in synthetic_inputs(hw):
                yield [(data - 127.5) / 128 if a.kind == "sface" else data]
        else:
            import cv2
            for path in files:
                image = cv2.imread(str(path))
                if image is None:
                    raise ValueError(f"Unreadable image: {path.name}")
                if a.kind == "sface":
                    if image.shape[:2] != (112, 112):
                        raise ValueError("SFace calibration must be aligned112x112 crops, never arbitrary resized portraits")
                    image = cv2.cvtColor(image, cv2.COLOR_BGR2RGB)
                else:
                    scale = min(hw[0] / image.shape[0], hw[1] / image.shape[1])
                    # Match the C++ preprocessing contract's positive half-up
                    # dimension rounding, including unusual aspect ratios.
                    resized = cv2.resize(image, (max(1, math.floor(image.shape[1] * scale + .5)),
                                                max(1, math.floor(image.shape[0] * scale + .5))), interpolation=cv2.INTER_LINEAR)
                    image = np.zeros((*hw, 3), dtype=np.uint8)
                    image[:resized.shape[0], :resized.shape[1]] = resized
                data = image[np.newaxis].astype(np.float32)
                yield [(data - 127.5) / 128 if a.kind == "sface" else data]

    converter = tf.lite.TFLiteConverter.from_concrete_functions([concrete], module)
    converter.optimizations = [tf.lite.Optimize.DEFAULT]
    converter.representative_dataset = representative
    converter.target_spec.supported_ops = [tf.lite.OpsSet.TFLITE_BUILTINS_INT8]
    converter.inference_input_type = tf.int8
    converter.inference_output_type = tf.int8
    tflite = converter.convert()
    original_tflite = tflite
    tflite, expanded_constants = expand_mul_constants(tflite)
    a.output.mkdir(parents=True, exist_ok=True)
    target = a.output / f"{a.kind}_candidate_int8.tflite"
    interpreter = tf.lite.Interpreter(model_content=tflite, num_threads=2)
    interpreter.allocate_tensors()
    def descriptor(v):
        return {"name":v["name"], "tensor_index":int(v["index"]), "shape":v["shape"].tolist(), "dtype":str(v["dtype"]),
                "quantization":list(v["quantization"])}
    report = {
        "status":"synthetic_compile_smoke_only" if a.synthetic_calibration_smoke_only else "candidate_needs_device_and_accuracy_validation",
        "source_sha256":sha, "candidate_sha256":hashlib.sha256(tflite).hexdigest(),
        "size_bytes":len(tflite), "calibration_count":8 if a.synthetic_calibration_smoke_only else len(files),
        "conversion_tensorflow_version":tf.__version__, "conversion_onnx_version":onnx.__version__,
        "validation_onnxruntime_version":ort.__version__, "numpy_version":np.__version__,
        "float_translation_max_absolute_error":max_error,
        "float_translation_max_relative_error":max_rel_error,
        "inputs":[descriptor(v) for v in interpreter.get_input_details()],
        "outputs":[descriptor(v) for v in interpreter.get_output_details()],
        "operators":dict(collections.Counter(v["op_name"] for v in interpreter._get_ops_details() if v["op_name"] != "DELEGATE")),
        "expanded_channel_constants": expanded_constants,
        "preprocessing":"raw BGR0..255 NHWC; aspect-preserving resize to fit640x384 then zero-pad bottom/right" if a.kind == "yunet" else "five-landmark aligned112x112, RGB NHWC, (pixel-127.5)/128 before quantization",
        "device_backend":"a9-dlpu-tflite", "device_load_verified":False,
        "recognition_accuracy_verified":False, "use_for_enrollment":False,
        "notes":"No personal images uploaded. Synthetic calibration does not measure recognition accuracy. Do not deploy this smoke artifact as a production face model."
    }
    input_info = interpreter.get_input_details()[0]
    s, z = input_info["quantization"]
    sample = next(synthetic_inputs(hw, 1))
    if a.kind == "sface":
        sample = (sample - 127.5) / 128
    q = np.clip(np.rint(sample / s + z), -128, 127).astype(np.int8)
    interpreter.set_tensor(input_info["index"], q)
    interpreter.invoke()
    original_interpreter = tf.lite.Interpreter(model_content=original_tflite, num_threads=2)
    original_interpreter.allocate_tensors()
    original_input = original_interpreter.get_input_details()[0]
    original_interpreter.set_tensor(original_input["index"], q)
    original_interpreter.invoke()
    for old, new in zip(original_interpreter.get_output_details(), interpreter.get_output_details()):
        if not np.array_equal(original_interpreter.get_tensor(old["index"]), interpreter.get_tensor(new["index"])):
            raise RuntimeError("Constant expansion changed quantized inference output")
    report["constant_shape_rewrite_host_output_exact_match"] = True
    report["host_int8_inference_verified"] = True
    report["output_semantics"] = {key: descriptor(value) for key, value in interpreter.get_signature_runner().get_output_details().items()}
    tensors = {v["index"]: v for v in interpreter.get_tensor_details()}
    report["unquantized_float_tensor_count"] = sum(v["dtype"] == np.float32 for v in tensors.values())
    if report["unquantized_float_tensor_count"]:
        raise RuntimeError("Candidate still contains float tensors")
    for operation in interpreter._get_ops_details():
        if operation["op_name"] != "MUL":
            continue
        variable = [tensors[int(index)] for index in operation["inputs"]]
        if len(variable[0]["shape"]) != 4 or len(variable[1]["shape"]) != 4:
            raise RuntimeError("Candidate MUL inputs do not use explicit 4D shapes")
    report["mul_shapes_are_4d"] = True
    runtime_contract = build_yunet_runtime_contract(report) if a.kind == "yunet" else None
    # Only publish outputs after every host check has passed. The report still
    # explicitly records that device compilation and accuracy are unverified.
    target.write_bytes(tflite)
    (a.output / f"{a.kind}_candidate_report.json").write_text(json.dumps(report, indent=2) + "\n")
    if runtime_contract:
        (a.output / "yunet_runtime.json").write_text(json.dumps(runtime_contract, indent=2) + "\n")
    print(json.dumps(report, indent=2), flush=True)


if __name__ == "__main__":
    main()
