// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#include "larod_model.hpp"

#include <larod.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <mutex>
#include <stdexcept>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace face_lab {
namespace {
constexpr std::size_t kMaxModelBytes = 32u * 1024u * 1024u;
constexpr std::size_t kMaxTensorBytes = 32u * 1024u * 1024u;
constexpr std::size_t kMaxMappedBytes = 64u * 1024u * 1024u;
constexpr std::size_t kMaxOutputs = 32;
constexpr std::size_t kMaxTensorRank = 8;
using Clock = std::chrono::steady_clock;

std::mutex& larod_mutex() {
    static std::mutex mutex;
    return mutex;
}

double elapsed_ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

[[noreturn]] void invalid(const std::string& reason) {
    throw std::runtime_error("ARTPEC-9 DLPU: " + reason);
}

[[noreturn]] void system_failure(const char* stage) {
    const int saved_errno = errno;
    invalid(std::string(stage) + ": " + std::strerror(saved_errno));
}

class Error {
public:
    ~Error() { larodClearError(&value_); }
    larodError** out() { larodClearError(&value_); return &value_; }
    [[noreturn]] void fail(const char* stage) const {
        invalid(std::string(stage) + ": " +
                (value_ && value_->msg ? value_->msg : "Larod returned no error details") +
                (value_ ? " (code " + std::to_string(value_->code) + ")" : ""));
    }
private:
    larodError* value_ = nullptr;
};

std::size_t checked_multiply(std::size_t a, std::size_t b) {
    if (!a || !b || a > kMaxTensorBytes / b)
        invalid("tensor dimensions or pitches exceed the memory limit");
    return a * b;
}

// Owns a mapping only. AllocModel* tensor file descriptors are owned by Impl
// and closed once, including when several tensors refer to a shared buffer.
struct Mapping {
    LarodTensorInfo info;
    int fd = -1;
    std::uint8_t* address = nullptr;
    std::size_t capacity = 0;
    std::size_t offset = 0;
    std::size_t span = 0;
    bool dma = false;
    bool contiguous = false;

    Mapping() = default;
    Mapping(const Mapping&) = delete;
    Mapping& operator=(const Mapping&) = delete;
    Mapping(Mapping&& other) noexcept
        : info(std::move(other.info)), fd(other.fd), address(other.address),
          capacity(other.capacity), offset(other.offset), span(other.span),
          dma(other.dma), contiguous(other.contiguous) {
        other.address = nullptr;
    }
    Mapping& operator=(Mapping&&) = delete;
    ~Mapping() { if (address) munmap(address, capacity); }

    void synchronize(bool start, bool write) const {
        if (!dma) return;
        dma_buf_sync sync{};
        sync.flags = (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) |
                     (write ? DMA_BUF_SYNC_WRITE : DMA_BUF_SYNC_READ);
        int result;
        do { result = ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync); } while (result < 0 && errno == EINTR);
        if (result < 0) system_failure(start ? "DMA buffer access start" : "DMA buffer access end");
    }

    void copy_packed(const std::uint8_t* source, std::uint8_t* target, bool into_mapping) const {
        if (contiguous) {
            std::memcpy(target, source, info.packed_bytes);
            return;
        }
        // Copy the contiguous innermost dimension as a row. Row indices use
        // the checked strides, so per-pixel/channel and row padding both work.
        const auto row = info.dimensions.back();
        const auto rows = info.packed_bytes / row;
        for (std::size_t flat = 0; flat < rows; ++flat) {
            std::size_t remainder = flat;
            std::size_t mapped_offset = 0;
            for (std::size_t axis = info.dimensions.size() - 1; axis-- > 0;) {
                mapped_offset += (remainder % info.dimensions[axis]) * info.byte_strides[axis];
                remainder /= info.dimensions[axis];
            }
            const auto packed_offset = flat * row;
            std::memcpy(target + (into_mapping ? mapped_offset : packed_offset),
                        source + (into_mapping ? packed_offset : mapped_offset), row);
        }
    }

    void write(const std::uint8_t* input) const {
        synchronize(true, true);
        // Padding is deterministic and never contains data left by a prior
        // job. It is outside the logical model input, not a quantized pixel.
        std::memset(address + offset, 0, span);
        copy_packed(input, address + offset, true);
        synchronize(false, true);
    }

    void read(std::uint8_t* output) const {
        synchronize(true, false);
        copy_packed(address + offset, output, false);
        synchronize(false, false);
    }
};

Mapping map_tensor(larodTensor* tensor, bool input, std::size_t& total_mapped) {
    Mapping result;
    Error error;
    const auto* dims = larodGetTensorDims(tensor, error.out());
    if (!dims) error.fail("read tensor dimensions");
    if (!dims->len || dims->len > kMaxTensorRank || dims->len > LAROD_TENSOR_MAX_LEN)
        invalid("tensor rank is unspecified or unsupported");
    result.info.dimensions.assign(dims->dims, dims->dims + dims->len);
    result.info.packed_bytes = 1;
    for (const auto dim : result.info.dimensions)
        result.info.packed_bytes = checked_multiply(result.info.packed_bytes, dim);

    const auto data_type = larodGetTensorDataType(tensor, error.out());
    if (data_type == LAROD_TENSOR_DATA_TYPE_INVALID) error.fail("read tensor data type");
    if (data_type != LAROD_TENSOR_DATA_TYPE_INT8 && data_type != LAROD_TENSOR_DATA_TYPE_UINT8)
        invalid("expected an explicitly typed int8 or uint8 tensor");
    result.info.type = data_type == LAROD_TENSOR_DATA_TYPE_INT8 ? LarodElementType::Int8 : LarodElementType::UInt8;
    const auto layout = larodGetTensorLayout(tensor, error.out());
    if (layout == LAROD_TENSOR_LAYOUT_INVALID) error.fail("read tensor layout");
    if (layout != LAROD_TENSOR_LAYOUT_UNSPECIFIED && layout != LAROD_TENSOR_LAYOUT_NHWC &&
        layout != LAROD_TENSOR_LAYOUT_NCHW)
        invalid("unsupported tensor layout");
    // TFLite image inputs use NHWC. Output heads can be rank 2/3 and have no
    // named image layout; their exact dimensions are verified by the caller.
    if (input && (result.info.dimensions.size() != 4 || layout == LAROD_TENSOR_LAYOUT_NCHW))
        invalid("expected a four-dimensional NHWC model input");

    const char* name = larodGetTensorName(tensor, error.out());
    if (!name) error.fail("read tensor name");
    const auto name_size = strnlen(name, 513);
    if (name_size > 512) invalid("tensor name is too long");
    result.info.name.assign(name, name_size);
    if (!larodGetTensorFdSize(tensor, &result.capacity, error.out())) error.fail("read tensor capacity");
    const auto fd_offset = larodGetTensorFdOffset(tensor, error.out());
    if (fd_offset < 0) error.fail("read tensor offset");
    if (!result.capacity || result.capacity > kMaxTensorBytes ||
        static_cast<std::uint64_t>(fd_offset) >= result.capacity)
        invalid("tensor offset or allocation capacity is out of bounds");
    result.offset = static_cast<std::size_t>(fd_offset);
    result.fd = larodGetTensorFd(tensor, error.out());
    if (result.fd < 0) error.fail("read tensor descriptor");
    std::uint32_t properties = 0;
    if (!larodGetTensorFdProps(tensor, &properties, error.out())) error.fail("read tensor buffer properties");
    if (!(properties & LAROD_FD_PROP_MAP)) invalid("Larod did not allocate a mappable tensor");
    result.dma = (properties & LAROD_FD_PROP_DMABUF) != 0;

    const auto* pitches = larodGetTensorPitches(tensor, error.out());
    if (!pitches) error.fail("read tensor pitches");
    result.info.byte_strides.resize(dims->len);
    result.info.byte_strides.back() = 1;
    if (pitches->len == 0) {
        // An unspecified stride is accepted only with an exact tight capacity;
        // a larger allocation could hide an unknown alignment requirement.
        if (result.capacity - result.offset != result.info.packed_bytes)
            invalid("tensor pitches are unspecified for a padded allocation");
        for (std::size_t i = dims->len - 1; i > 0; --i)
            result.info.byte_strides[i - 1] = checked_multiply(result.info.byte_strides[i], dims->dims[i]);
        result.span = result.info.packed_bytes;
    } else {
        if (pitches->len != dims->len) invalid("tensor pitches do not match the tensor rank");
        for (std::size_t i = 0; i + 1 < dims->len; ++i)
            result.info.byte_strides[i] = pitches->pitches[i + 1];
        for (std::size_t i = 0; i < dims->len; ++i) {
            const auto required = checked_multiply(result.info.byte_strides[i], dims->dims[i]);
            if (pitches->pitches[i] < required || pitches->pitches[i] > kMaxTensorBytes)
                invalid("tensor pitches overlap or exceed the memory limit");
        }
        result.span = pitches->pitches[0];
    }
    if (result.span > result.capacity - result.offset)
        invalid("tensor data extends beyond its allocation");
    if (total_mapped > kMaxMappedBytes - result.capacity)
        invalid("model tensor allocations exceed the total memory limit");
    struct stat buffer_stat{};
    if (fstat(result.fd, &buffer_stat) != 0) system_failure("inspect tensor descriptor");
    // Regular-backed fds must actually be at least as large as their claimed
    // mapping, otherwise touching mmap data would raise SIGBUS. DMA buffers can
    // have a size of zero in stat; Larod's capacity is authoritative there.
    if (!result.dma && (buffer_stat.st_size < 0 ||
        static_cast<std::uint64_t>(buffer_stat.st_size) < result.capacity))
        invalid("tensor allocation exceeds the backing file size");

    void* mapping = mmap(nullptr, result.capacity, input ? PROT_READ | PROT_WRITE : PROT_READ,
                         MAP_SHARED, result.fd, 0);
    if (mapping == MAP_FAILED) system_failure("map tensor allocation");
    result.address = static_cast<std::uint8_t*>(mapping);
    total_mapped += result.capacity;
    result.contiguous = true;
    std::size_t expected_stride = 1;
    for (std::size_t i = dims->len; i-- > 0;) {
        if (result.info.byte_strides[i] != expected_stride) result.contiguous = false;
        expected_stride = checked_multiply(expected_stride, dims->dims[i]);
    }
    return result;
}

}  // namespace

struct LarodModel::Impl {
    larodConnection* connection = nullptr;
    larodModel* model = nullptr;
    larodJobRequest* job = nullptr;
    larodTensor** input_tensors = nullptr;
    larodTensor** output_tensors = nullptr;
    std::size_t input_count = 0, output_count = 0;
    int model_fd = -1;
    std::vector<Mapping> inputs_mapped, outputs_mapped;
    std::vector<LarodTensorInfo> output_info;
    std::vector<std::vector<std::uint8_t>> packed_outputs;
    std::string active_backend;
    double loading_ms = 0, job_ms = 0;
    bool failed = false;

    ~Impl() {
        std::lock_guard<std::mutex> lock(larod_mutex());
        larodDestroyJobRequest(&job);
        inputs_mapped.clear();
        outputs_mapped.clear();
        // No allocating container in cleanup: at most 33 descriptors. Do not
        // close an aliased descriptor twice, including on partial construction.
        int seen[kMaxOutputs + 1]{};
        std::size_t seen_count = 0;
        const auto close_fds = [&](larodTensor** tensors, std::size_t count) {
            for (std::size_t i = 0; tensors && i < count; ++i) {
                const int fd = larodGetTensorFd(tensors[i], nullptr);
                if (fd >= 0 && std::find(seen, seen + seen_count, fd) == seen + seen_count) {
                    close(fd);
                    if (seen_count < kMaxOutputs + 1) seen[seen_count++] = fd;
                }
            }
        };
        close_fds(input_tensors, input_count);
        close_fds(output_tensors, output_count);
        if (input_tensors) larodDestroyTensors(connection, &input_tensors, input_count, nullptr);
        if (output_tensors) larodDestroyTensors(connection, &output_tensors, output_count, nullptr);
        // Private models and tracked buffers are released by disconnect.
        larodDestroyModel(&model);
        if (model_fd >= 0) close(model_fd);
        if (connection) larodDisconnect(&connection, nullptr);
    }

    void initialize(const std::string& path) {
        Error error;
        model_fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (model_fd < 0) system_failure("open detector model");
        struct stat model_stat{};
        if (fstat(model_fd, &model_stat) != 0) system_failure("inspect detector model");
        if (!S_ISREG(model_stat.st_mode) || model_stat.st_size <= 0 ||
            static_cast<std::uint64_t>(model_stat.st_size) > kMaxModelBytes)
            invalid("detector model is not a bounded regular file");
        if (!larodConnect(&connection, error.out())) error.fail("connect to Larod");
        const auto* device = larodGetDevice(connection, LarodModel::kBackend, 0, error.out());
        if (!device) error.fail("find a9-dlpu-tflite (check the manifest DLPU resource)");
        const auto started = Clock::now();
        model = larodLoadModel(connection, model_fd, device, LAROD_ACCESS_PRIVATE,
                               "face-lab-yunet", nullptr, error.out());
        loading_ms = elapsed_ms(started);
        if (!model) error.fail("compile/load YuNet on a9-dlpu-tflite");
        const auto* active_device = larodGetModelDevice(model, error.out());
        if (!active_device) error.fail("read active model device");
        const char* active_name = larodGetDeviceName(active_device, error.out());
        if (!active_name) error.fail("read active model backend");
        if (std::strcmp(active_name, LarodModel::kBackend) != 0)
            invalid("Larod returned a different backend; refusing to report it as DLPU");
        active_backend = active_name;
        const auto expected_inputs = larodGetModelNumInputs(model, error.out());
        if (expected_inputs != 1) invalid("detector model must have exactly one input");
        const auto expected_outputs = larodGetModelNumOutputs(model, error.out());
        if (!expected_outputs || expected_outputs > kMaxOutputs)
            invalid("detector model has an unsupported output count");
        input_tensors = larodAllocModelInputs(connection, model, LAROD_FD_PROP_MAP,
                                              &input_count, nullptr, error.out());
        if (!input_tensors) error.fail("allocate model input");
        if (input_count != expected_inputs) invalid("Larod allocated an unexpected input count");
        output_tensors = larodAllocModelOutputs(connection, model, LAROD_FD_PROP_MAP,
                                                &output_count, nullptr, error.out());
        if (!output_tensors) error.fail("allocate model outputs");
        if (output_count != expected_outputs) invalid("Larod allocated an unexpected output count");
        std::size_t total_mapped = 0;
        inputs_mapped.reserve(input_count);
        outputs_mapped.reserve(output_count);
        output_info.reserve(output_count);
        packed_outputs.reserve(output_count);
        for (std::size_t i = 0; i < input_count; ++i)
            inputs_mapped.push_back(map_tensor(input_tensors[i], true, total_mapped));
        for (std::size_t i = 0; i < output_count; ++i) {
            outputs_mapped.push_back(map_tensor(output_tensors[i], false, total_mapped));
            output_info.push_back(outputs_mapped.back().info);
            packed_outputs.emplace_back(output_info.back().packed_bytes);
        }
        job = larodCreateJobRequest(model, input_tensors, input_count, output_tensors,
                                    output_count, nullptr, error.out());
        if (!job) error.fail("create reusable inference job");
    }
};

LarodModel::LarodModel(const std::string& model_path) : impl_(std::make_unique<Impl>()) {
    std::lock_guard<std::mutex> lock(larod_mutex());
    impl_->initialize(model_path);
}

LarodModel::~LarodModel() = default;
const LarodTensorInfo& LarodModel::input() const { return impl_->inputs_mapped.front().info; }
const std::vector<LarodTensorInfo>& LarodModel::outputs() const { return impl_->output_info; }
const std::string& LarodModel::backend() const { return impl_->active_backend; }
double LarodModel::load_ms() const { return impl_->loading_ms; }
double LarodModel::last_job_ms() const { return impl_->job_ms; }

const std::vector<std::vector<std::uint8_t>>& LarodModel::run(const std::uint8_t* input,
                                                            std::size_t bytes) {
    if (!input || bytes != this->input().packed_bytes)
        throw std::invalid_argument("ARTPEC-9 DLPU: incorrect packed input byte count");
    std::lock_guard<std::mutex> lock(larod_mutex());
    if (impl_->failed) invalid("inference session has failed and must be recreated");
    try {
        impl_->inputs_mapped.front().write(input);
        Error error;
        const auto started = Clock::now();
        const bool success = larodRunJob(impl_->connection, impl_->job, error.out());
        impl_->job_ms = elapsed_ms(started);
        if (!success) error.fail("run YuNet inference");
        for (std::size_t i = 0; i < impl_->outputs_mapped.size(); ++i)
            impl_->outputs_mapped[i].read(impl_->packed_outputs[i].data());
    } catch (...) {
        impl_->failed = true;
        throw;
    }
    return impl_->packed_outputs;
}

}  // namespace face_lab
