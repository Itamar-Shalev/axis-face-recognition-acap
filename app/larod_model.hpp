// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace face_lab {

enum class LarodElementType { Int8, UInt8 };

// Byte strides are conventional element strides, not larodTensorPitches:
// Larod's pitches[0] is the entire padded tensor; pitches[i + 1] is the
// stride of dimension i. The last dimension always has one-byte elements.
struct LarodTensorInfo {
    std::string name;
    std::vector<std::size_t> dimensions;
    std::vector<std::size_t> byte_strides;
    LarodElementType type = LarodElementType::Int8;
    std::size_t packed_bytes = 0;
};

// Synchronous, single-input int8/uint8 model session. Construct and run in the
// application's isolated DLPU worker, not its HTTP or camera capture thread.
// Larod does not expose a public cancellation/timeout API; a caller needing a
// hard deadline must supervise that worker process. Never destroy this object
// concurrently with a call to run(). All Larod calls made by this wrapper are
// serialized because the documented C library is not thread safe.
class LarodModel {
public:
    static constexpr const char* kBackend = "a9-dlpu-tflite";

    explicit LarodModel(const std::string& model_path);
    ~LarodModel();
    LarodModel(const LarodModel&) = delete;
    LarodModel& operator=(const LarodModel&) = delete;
    LarodModel(LarodModel&&) = delete;
    LarodModel& operator=(LarodModel&&) = delete;

    const LarodTensorInfo& input() const;
    const std::vector<LarodTensorInfo>& outputs() const;
    const std::string& backend() const;
    double load_ms() const;
    double last_job_ms() const;

    // Input and output buffers contain tightly packed values in model port
    // order. Signed values retain their raw int8 representation. No tensor
    // quantization, layout change, or decoder semantics are inferred here.
    // Returned storage is reused and valid until the next run or destruction.
    // A runtime/DMA failure poisons the session; create a new worker/session.
    const std::vector<std::vector<std::uint8_t>>& run(const std::uint8_t* input,
                                                    std::size_t bytes);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace face_lab
