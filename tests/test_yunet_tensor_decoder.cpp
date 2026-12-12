// SPDX-License-Identifier: MIT
#include "../app/yunet_tensor_decoder.hpp"

#include <cstdlib>
#include <functional>
#include <iostream>
#include <limits>

namespace {
using namespace face_lab::yunet;
using nlohmann::json;
unsigned checks = 0;
void require(bool condition, const char* description) {
    ++checks;
    if (!condition) { std::cerr << "FAIL: " << description << '\n'; std::exit(1); }
}
void rejects(const std::function<void()>& fn, const char* description) {
    try { fn(); require(false, description); } catch (const std::invalid_argument&) { ++checks; }
}
bool close(float a, float b) { return std::abs(a - b) < 0.0001f; }

json fixture() {
    json j = {{"schema_version", 1}, {"kind", "yunet"}, {"backend", "a9-dlpu-tflite"},
        {"model_sha256", std::string(64, 'a')}, {"source_sha256", kSourceSha256},
        {"calibration", {{"kind", "representative_images"}, {"count", 100}}},
        {"preprocessing", {{"layout", "NHWC"}, {"color_order", "BGR"}, {"resize", "fit_top_left"},
                            {"interpolation", "linear"}, {"normalization", "none"}, {"pad_value", 0}}},
        {"validation", {{"host_int8_inference_verified", true}, {"constant_shape_rewrite_exact", true},
                        {"float_translation_max_relative_error", 0.00001}, {"device_load_verified", false}, {"accuracy_verified", false}}},
        {"input", {{"port", 0}, {"tensor_index", 0}, {"name", "image"}, {"shape", {1, 384, 640, 3}},
                   {"dtype", "int8"}, {"scale", 1.0}, {"zero_point", -128}}}, {"outputs", json::array()}};
    // Deliberately neither head nor stride order: bindings are port metadata.
    const std::vector<std::string> semantics = {"bbox_16", "cls_16", "cls_8", "kps_32", "obj_8", "obj_32",
                                               "kps_16", "cls_32", "obj_16", "kps_8", "bbox_32", "bbox_8"};
    for (std::size_t port = 0; port < semantics.size(); ++port) {
        const auto& semantic = semantics[port];
        const int stride = std::stoi(semantic.substr(semantic.find('_') + 1));
        const int channels = semantic.rfind("bbox", 0) == 0 ? 4 : semantic.rfind("kps", 0) == 0 ? 10 : 1;
        const bool score = channels == 1;
        j["outputs"].push_back({{"port", port}, {"tensor_index", 100 + port}, {"name", "output_" + std::to_string(port)},
            {"semantic", semantic}, {"shape", {1, (384 / stride) * (640 / stride), channels}}, {"dtype", "int8"},
            {"scale", score ? 1.0 / 256 : .125}, {"zero_point", score ? -128 : 0}});
    }
    return j;
}

struct Outputs {
    Contract contract = parse_contract(fixture());
    std::vector<std::vector<std::uint8_t>> storage;
    std::vector<ByteView> views;
    Outputs() {
        for (const auto& t : contract.outputs) storage.emplace_back(t.bytes, static_cast<std::uint8_t>(t.zero_point));
        for (const auto& b : storage) views.push_back({b.data(), b.size()});
    }
    std::size_t port(const std::string& semantic) const {
        for (const auto& t : contract.outputs) if (t.semantic == semantic) return t.port;
        throw std::runtime_error("missing fixture head");
    }
    void activate(int stride, int x, int y, int quantized_score = 127) {
        const auto suffix = "_" + std::to_string(stride);
        const auto index = std::size_t(y) * (640 / stride) + x;
        storage[port("cls" + suffix)][index] = static_cast<std::uint8_t>(quantized_score);
        storage[port("obj" + suffix)][index] = static_cast<std::uint8_t>(quantized_score);
    }
};
}

int main() {
    auto j = fixture();
    auto c = parse_contract(j);
    require(c.outputs[0].semantic == "bbox_16" && c.outputs[11].semantic == "bbox_8", "port order is preserved independently of semantic names");
    require(c.input.bytes == 737280 && c.outputs[11].bytes == 15360, "tensor byte counts derive from bounded shapes");
    require(!c.device_load_verified && !c.accuracy_verified, "host checks do not claim camera support or accuracy");
    const auto bad = [&](const std::function<void(json&)>& mutate) { auto v = fixture(); mutate(v); (void)parse_contract(v); };
    rejects([&] { bad([](json& v) { v["schema_version"] = 2; }); }, "unknown schema rejected");
    rejects([&] { bad([](json& v) { v["backend"] = "armnn-cpu-tflite"; }); }, "CPU cannot masquerade as DLPU");
    rejects([&] { bad([](json& v) { v["source_sha256"] = std::string(64, 'a'); }); }, "unapproved source rejected");
    rejects([&] { bad([](json& v) { v["model_sha256"] = "../model"; }); }, "invalid model hash rejected");
    rejects([&] { bad([](json& v) { v["calibration"]["count"] = 99; }); }, "insufficient real calibration rejected");
    rejects([&] { bad([](json& v) { v["calibration"]["count"] = 100.0; }); }, "fractional JSON type rejected for counts");
    rejects([&] { bad([](json& v) { v["calibration"]["kind"] = "synthetic_smoke"; }); }, "synthetic smoke never loads by default");
    auto smoke = fixture(); smoke["calibration"] = {{"kind", "synthetic_smoke"}, {"count", 8}};
    require(parse_contract(smoke, true).synthetic, "diagnostics can explicitly inspect smoke contracts");
    rejects([&] { bad([](json& v) { v["preprocessing"]["color_order"] = "RGB"; }); }, "wrong input color order rejected");
    rejects([&] { bad([](json& v) { v["input"]["shape"] = {1, 3, 384, 640}; }); }, "NCHW input rejected");
    rejects([&] { bad([](json& v) { v["input"]["dtype"] = "float32"; }); }, "float input rejected");
    rejects([&] { bad([](json& v) { v["input"]["scale"] = 0; }); }, "zero scale rejected");
    rejects([&] { bad([](json& v) { v["input"]["scale"] = std::numeric_limits<double>::infinity(); }); }, "infinite scale rejected");
    rejects([&] { bad([](json& v) { v["input"]["zero_point"] = -129; }); }, "out of range signed zero point rejected");
    rejects([&] { bad([](json& v) { v["outputs"][1]["port"] = 0; }); }, "duplicate port rejected");
    rejects([&] { bad([](json& v) { v["outputs"][1]["tensor_index"] = 100; }); }, "duplicate graph tensor rejected");
    rejects([&] { bad([](json& v) { v["outputs"][1]["name"] = "output_0"; }); }, "duplicate runtime name rejected");
    rejects([&] { bad([](json& v) { v["outputs"][1]["semantic"] = "obj_99"; }); }, "unknown output head rejected");
    rejects([&] { bad([](json& v) { v["outputs"][1]["shape"] = {1, 960, 10}; }); }, "semantic shape mismatch rejected");
    rejects([&] { bad([](json& v) { v["outputs"][1]["shape"] = {1, 100000000, 100000000}; }); }, "oversized shapes rejected before multiplication overflow");
    rejects([&] { bad([](json& v) { v["outputs"].erase(0); }); }, "missing head rejected");
    rejects([&] { bad([](json& v) { v["validation"]["host_int8_inference_verified"] = false; }); }, "failed host inference rejected");
    rejects([&] { bad([](json& v) { v["validation"]["float_translation_max_relative_error"] = .01; }); }, "failed translation parity rejected");
    rejects([&] { (void)parse_contract(json::object()); }, "missing keys produce controlled error");

    const auto landscape = make_transform(1280, 720);
    require(landscape.resized_width == 640 && landscape.resized_height == 360, "16:9 view pads bottom to384");
    const auto portrait = make_transform(300, 600);
    require(portrait.resized_width == 192 && portrait.resized_height == 384, "portrait preserves aspect and pads right");
    const auto tiny = make_transform(1, 65535);
    require(tiny.resized_width == 1 && tiny.resized_height == 384, "extreme aspect ratio cannot produce zero dimension");
    const auto halfway = make_transform(1280, 721);
    require(halfway.resized_height == 361, "halfway resize rounds up identically to model calibration");
    rejects([&] { (void)make_transform(0, 720); }, "empty source rejected");
    rejects([&] { (void)make_transform(100000, 720); }, "unsupported source dimensions rejected");
    std::vector<std::uint8_t> resized(std::size_t(landscape.resized_width) * landscape.resized_height * 3, 0), quantized;
    resized[0] = 0; resized[1] = 255; resized[2] = 17;
    quantize_bgr(c, resized.data(), resized.size(), landscape, quantized);
    require(quantized.size() == kInputBytes && quantized[0] == 128 && quantized[1] == 127 && quantized[2] == 145, "raw BGR quantizes without channel swapping");
    require(quantized[640 * 360 * 3] == 128 && quantized.back() == 128, "padding uses quantized real zero");
    auto rounded_json = fixture(); rounded_json["input"]["scale"] = 2.0;
    const auto rounded = parse_contract(rounded_json);
    resized[0] = 1; resized[1] = 3; resized[2] = 5;
    quantize_bgr(rounded, resized.data(), resized.size(), landscape, quantized);
    require(quantized[0] == 128 && quantized[1] == 130 && quantized[2] == 130, "quantization uses deterministic ties-to-even rounding");
    auto unsigned_json = fixture(); unsigned_json["input"]["dtype"] = "uint8";
    unsigned_json["input"]["zero_point"] = 0; unsigned_json["input"]["scale"] = .5;
    resized[0] = 255;
    quantize_bgr(parse_contract(unsigned_json), resized.data(), resized.size(), landscape, quantized);
    require(quantized[0] == 255, "unsigned quantization saturates instead of wrapping");
    for (std::size_t value = 0; value < 256; ++value) resized[value] = static_cast<std::uint8_t>(value);
    for (const auto* candidate : std::array<const Contract*, 2>{&c, &rounded}) {
        quantize_bgr(*candidate, resized.data(), resized.size(), landscape, quantized);
        for (std::size_t value = 0; value < 256; ++value)
            require(quantized[value] == static_cast<std::uint8_t>(detail::quantized(value, candidate->input)),
                    "all lookup entries preserve scalar quantization exactly");
    }
    rejects([&] { quantize_bgr(c, resized.data(), resized.size() - 1, landscape, quantized); }, "short packed input rejected");

    Outputs empty;
    require(decode(empty.contract, empty.views, landscape, .5, .3, 500).empty(), "zero confidence yields no faces");
    Outputs one; one.activate(8, 20, 10);
    const auto faces = decode(one.contract, one.views, landscape, .5, .3, 500);
    require(faces.size() == 1, "one quantized high confidence anchor decoded");
    const auto& f = faces.at(0);
    require(close(f[0], 312) && close(f[1], 152) && close(f[2], 16) && close(f[3], 16), "bbox uses center offsets/exponential size then original-image scaling");
    require(close(f[4], 320) && close(f[5], 160) && close(f[12], 320) && close(f[13], 160), "all five landmarks mapped to original image");
    require(close(f[14], 255.f / 256), "score uses clamped sqrt classification*objectness");
    Outputs mixed_score; mixed_score.activate(8, 20, 10, 0);
    mixed_score.storage[mixed_score.port("obj_8")][10 * 80 + 20] = 127;
    const auto mixed = decode(mixed_score.contract, mixed_score.views, landscape, .5, .3, 500);
    require(mixed.size() == 1 && close(mixed[0][14], std::sqrt(.5f * (255.f / 256))), "classification and objectness retain separate bindings");
    Outputs negative_offset; negative_offset.activate(8, 20, 10);
    negative_offset.storage[negative_offset.port("bbox_8")][(10 * 80 + 20) * 4] = 254;  // int8 -2 => -.25.
    require(close(decode(negative_offset.contract, negative_offset.views, landscape, .5, .3, 500)[0][0], 308), "signed byte values dequantize correctly");
    Outputs padded; padded.activate(8, 20, 46);
    require(decode(padded.contract, padded.views, landscape, .5, .3, 500).empty(), "detections in bottom padding rejected");
    Outputs edge; edge.activate(8, 20, 44);
    edge.storage[edge.port("kps_8")][(44 * 80 + 20) * 10 + 1] = 16;  // 352 + 2*8 outside valid360.
    require(decode(edge.contract, edge.views, landscape, .5, .3, 500).empty(), "landmarks in padded region rejected");
    Outputs duplicates; duplicates.activate(8, 20, 10, 127); duplicates.activate(16, 10, 5, 100);
    require(decode(duplicates.contract, duplicates.views, landscape, .5, .2, 500).size() == 1, "integer-box NMS removes overlapping lower-score anchor");
    require(decode(duplicates.contract, duplicates.views, landscape, .5, .3, 500).size() == 2, "NMS respects intersection-over-union threshold");
    Outputs several; several.activate(8, 20, 10, 100); several.activate(8, 25, 10, 127); several.activate(8, 30, 10, 110);
    const auto top = decode(several.contract, several.views, landscape, .5, .3, 2);
    require(top.size() == 2 && top[0][0] > 390 && top[0][0] < 400 && top[1][0] > 470, "top-k truncates score-sorted candidates before NMS");
    auto short_views = one.views; short_views[0].size -= 1;
    rejects([&] { (void)decode(one.contract, short_views, landscape, .5, .3, 500); }, "truncated output rejected before access");
    rejects([&] { (void)decode(one.contract, one.views, landscape, std::numeric_limits<float>::quiet_NaN(), .3, 500); }, "NaN threshold rejected");
    rejects([&] { (void)decode(one.contract, one.views, landscape, .5, .3, 0); }, "invalid top-k rejected");
    std::cout << "PASS: " << checks << " YuNet contract, quantization, geometry and NMS checks\n";
}
