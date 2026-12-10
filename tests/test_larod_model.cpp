// SPDX-License-Identifier: MIT
// Lifecycle/transport regression tests using real mmap-backed temporary files
// and a deliberately small fake Larod service. This does NOT emulate a DLPU.
#include "larod_model.hpp"
#include <larod.h>
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {
int assertions = 0;
void expect(bool value, const std::string& what) {
    ++assertions;
    if (!value) throw std::runtime_error("FAILED: " + what);
}
void throws(const std::function<void()>& action, const std::string& part) {
    try { action(); } catch (const std::exception& e) {
        expect(std::string(e.what()).find(part) != std::string::npos,
               "expected '" + part + "', got '" + e.what() + "'");
        return;
    }
    expect(false, "expected exception: " + part);
}
enum class Mode { Good, MissingDevice, LoadFailure, WrongBackend, AllocateFailure,
                  FloatOutput, BadPitch, OffsetOverflow, TruncatedBacking,
                  UnknownPadding, WrongRank, BadLayout, JobFailure, DmaFailure,
                  CreateJobFailure, TightUnspecified };
Mode mode = Mode::Good;
int sessions = 0, models = 0, tensors = 0, jobs = 0, errors = 0, calls = 0;
std::vector<int> descriptors;
void make_error(larodError** error, larodErrorCode code, const char* message) {
    if (error) { *error = new larodError{code, message}; ++errors; }
}
int buffer(std::size_t size) {
    char path[] = "/tmp/face-lab-larod-test-XXXXXX";
    const int fd = mkstemp(path);
    expect(fd >= 0, "temporary buffer allocated");
    unlink(path);
    expect(ftruncate(fd, static_cast<off_t>(size)) == 0, "temporary buffer sized");
    std::vector<unsigned char> fill(size, 0xEE);
    expect(write(fd, fill.data(), fill.size()) == static_cast<ssize_t>(fill.size()), "buffer initialized");
    descriptors.push_back(fd);
    return fd;
}
void clean() {
    expect(sessions == 0 && models == 0 && tensors == 0 && jobs == 0 && errors == 0,
           "all Larod resources released");
    for (const int fd : descriptors) {
        errno = 0;
        expect(fcntl(fd, F_GETFD) < 0 && errno == EBADF, "allocated descriptor closed");
    }
    descriptors.clear();
}
}

struct larodDevice { const char* name; };
struct larodConnection {};
struct larodModel {};
struct larodTensor {
    larodTensorDims dimensions{};
    larodTensorPitches pitches{};
    larodTensorDataType type = LAROD_TENSOR_DATA_TYPE_INT8;
    larodTensorLayout layout = LAROD_TENSOR_LAYOUT_UNSPECIFIED;
    const char* name = "head";
    int fd = -1;
    std::size_t capacity = 0;
    std::int64_t offset = 0;
    std::uint32_t properties = LAROD_FD_PROP_MAP | LAROD_FD_PROP_READWRITE;
};
struct larodJobRequest { larodTensor** inputs; larodTensor** outputs; };
static larodDevice device{"a9-dlpu-tflite"}, wrong_device{"armnn-cpu-tflite"};

extern "C" {
void larodClearError(larodError** error) { if (error && *error) { delete *error; *error = nullptr; --errors; } }
bool larodConnect(larodConnection** c, larodError**) {
    // Used only by the separate exec-worker integration test. The parent opens
    // an intentionally inheritable descriptor; the worker must close it before
    // any model/service activity. This code never ships in the application.
    if (const char* inherited = std::getenv("FACE_LAB_TEST_INHERITED_FD")) {
        errno = 0;
        expect(fcntl(std::atoi(inherited), F_GETFD) < 0 && errno == EBADF,
               "worker closed unrelated inherited descriptor");
    }
    *c = new larodConnection; ++sessions; return true;
}
bool larodDisconnect(larodConnection** c, larodError**) { if (*c) { delete *c; *c = nullptr; --sessions; } return true; }
const larodDevice* larodGetDevice(const larodConnection*, const char* name, std::uint32_t instance, larodError** error) {
    expect(std::string(name) == "a9-dlpu-tflite" && instance == 0, "only exact DLPU device requested");
    if (mode == Mode::MissingDevice) { make_error(error, LAROD_ERROR_PERMISSION, "resource denied"); return nullptr; }
    return &device;
}
const char* larodGetDeviceName(const larodDevice* d, larodError**) { return d->name; }
larodModel* larodLoadModel(larodConnection*, int fd, const larodDevice* d, larodAccess access,
                          const char*, const larodMap*, larodError** error) {
    expect(fd >= 0 && d == &device && access == LAROD_ACCESS_PRIVATE, "private model on requested backend");
    if (mode == Mode::LoadFailure) { make_error(error, LAROD_ERROR_LOAD_MODEL, "compiler rejected graph"); return nullptr; }
    ++models; return new larodModel;
}
void larodDestroyModel(larodModel** m) { if (*m) { delete *m; *m = nullptr; --models; } }
const larodDevice* larodGetModelDevice(const larodModel*, larodError**) { return mode == Mode::WrongBackend ? &wrong_device : &device; }
std::size_t larodGetModelNumInputs(const larodModel*, larodError**) { return 1; }
std::size_t larodGetModelNumOutputs(const larodModel*, larodError**) { return 2; }
larodTensor** larodAllocModelInputs(larodConnection*, const larodModel*, std::uint32_t properties,
                                   std::size_t* count, larodMap*, larodError**) {
    expect((properties & LAROD_FD_PROP_MAP) != 0, "mappable input requested");
    auto** out = new larodTensor*[1];
    out[0] = new larodTensor;
    ++tensors;
    *count = 1;
    auto& t = *out[0];
    t.dimensions = {{1, 2, 2, 3}, 4};
    t.pitches = {{20, 20, 10, 4}, 4};
    t.capacity = 24;
    t.offset = 4;
    t.layout = LAROD_TENSOR_LAYOUT_NHWC;
    t.name = "input";
    if (mode == Mode::TightUnspecified) { t.pitches.len = 0; t.capacity = 12; t.offset = 0; }
    t.fd = buffer(t.capacity);
    if (mode == Mode::BadPitch) t.pitches.pitches[2] = 7;
    if (mode == Mode::OffsetOverflow) t.offset = 5;
    if (mode == Mode::TruncatedBacking) t.capacity = 25;
    if (mode == Mode::UnknownPadding) t.pitches.len = 0;
    if (mode == Mode::WrongRank) t.dimensions.len = 0;
    if (mode == Mode::BadLayout) t.layout = LAROD_TENSOR_LAYOUT_NCHW;
    if (mode == Mode::DmaFailure) t.properties |= LAROD_FD_PROP_DMABUF;
    return out;
}
larodTensor** larodAllocModelOutputs(larodConnection*, const larodModel*, std::uint32_t properties,
                                    std::size_t* count, larodMap*, larodError** error) {
    expect((properties & LAROD_FD_PROP_MAP) != 0, "mappable outputs requested");
    if (mode == Mode::AllocateFailure) { make_error(error, LAROD_ERROR_JOB, "no buffer memory"); return nullptr; }
    auto** out = new larodTensor*[2];
    *count = 2;
    for (std::size_t i = 0; i < 2; ++i) { out[i] = new larodTensor; ++tensors; }
    out[0]->dimensions = {{1, 2, 3}, 3};
    out[0]->pitches = {{12, 12, 5}, 3};
    out[0]->capacity = 16;
    out[0]->offset = 4;
    out[0]->fd = buffer(16);
    out[1]->dimensions = {{2}, 1};
    out[1]->pitches = {{4}, 1};
    out[1]->capacity = 4;
    out[1]->type = LAROD_TENSOR_DATA_TYPE_UINT8;
    out[1]->fd = buffer(4);
    if (mode == Mode::FloatOutput) out[0]->type = LAROD_TENSOR_DATA_TYPE_FLOAT32;
    return out;
}
bool larodDestroyTensors(larodConnection*, larodTensor*** all, std::size_t count, larodError**) {
    if (*all) {
        for (std::size_t i = 0; i < count; ++i) { delete (*all)[i]; --tensors; }
        delete[] *all; *all = nullptr;
    }
    return true;
}
const larodTensorDims* larodGetTensorDims(const larodTensor* t, larodError**) { return &t->dimensions; }
const larodTensorPitches* larodGetTensorPitches(const larodTensor* t, larodError**) { return &t->pitches; }
larodTensorDataType larodGetTensorDataType(const larodTensor* t, larodError**) { return t->type; }
larodTensorLayout larodGetTensorLayout(const larodTensor* t, larodError**) { return t->layout; }
const char* larodGetTensorName(const larodTensor* t, larodError**) { return t->name; }
bool larodGetTensorFdSize(const larodTensor* t, std::size_t* s, larodError**) { *s = t->capacity; return true; }
std::int64_t larodGetTensorFdOffset(const larodTensor* t, larodError**) { return t->offset; }
int larodGetTensorFd(const larodTensor* t, larodError**) { return t->fd; }
bool larodGetTensorFdProps(const larodTensor* t, std::uint32_t* p, larodError**) { *p = t->properties; return true; }
larodJobRequest* larodCreateJobRequest(const larodModel*, larodTensor** in, std::size_t ni,
                                      larodTensor** out, std::size_t no, larodMap*, larodError** error) {
    expect(ni == 1 && no == 2, "model port counts preserved");
    if (mode == Mode::CreateJobFailure) { make_error(error, LAROD_ERROR_JOB, "cannot create job"); return nullptr; }
    ++jobs; return new larodJobRequest{in, out};
}
void larodDestroyJobRequest(larodJobRequest** job) { if (*job) { delete *job; *job = nullptr; --jobs; } }
bool larodRunJob(larodConnection*, const larodJobRequest* job, larodError** error) {
    ++calls;
    if (mode == Mode::JobFailure) { make_error(error, LAROD_ERROR_JOB, "inference failed"); return false; }
    std::vector<std::uint8_t> values(job->inputs[0]->capacity);
    expect(pread(job->inputs[0]->fd, values.data(), values.size(), 0) == static_cast<ssize_t>(values.size()), "read mapped input");
    if (mode == Mode::TightUnspecified) {
        for (std::size_t i = 0; i < 12; ++i) expect(values[i] == i + 1, "tight input order");
    } else {
        for (std::size_t i = 0; i < 4; ++i) expect(values[i] == 0xEE, "offset prefix untouched");
        for (std::size_t i = 0; i < 12; ++i) {
            const auto address = 4 + (i / 6) * 10 + ((i / 3) % 2) * 4 + i % 3;
            expect(values[address] == i + 1, "padded input logical values match");
            values[address] = 0;
        }
        for (std::size_t i = 4; i < values.size(); ++i) expect(values[i] == 0, "input padding initialized");
    }
    const std::uint8_t first[] = {11, 12, 13}, second[] = {14, 15, 16}, bytes[] = {128, 255};
    expect(pwrite(job->outputs[0]->fd, first, 3, 4) == 3, "first output row written");
    expect(pwrite(job->outputs[0]->fd, second, 3, 9) == 3, "second output row written");
    expect(pwrite(job->outputs[1]->fd, bytes, 2, 0) == 2, "second output port written");
    return true;
}
}

int main() {
    try {
        char path[] = "/tmp/face-lab-model-test-XXXXXX";
        int fd = mkstemp(path);
        expect(fd >= 0 && write(fd, "test", 4) == 4, "model fixture written");
        close(fd);
        const std::uint8_t input[] = {1,2,3,4,5,6,7,8,9,10,11,12};
        for (const auto good : {Mode::Good, Mode::TightUnspecified}) {
            mode = good;
            {
                face_lab::LarodModel model(path);
                expect(model.backend() == "a9-dlpu-tflite", "active backend exposed honestly");
                expect(model.input().dimensions == std::vector<std::size_t>({1,2,2,3}), "input dimensions exposed");
                expect(model.input().packed_bytes == sizeof(input), "packed input byte count");
                expect(model.outputs().size() == 2 && model.outputs()[1].type == face_lab::LarodElementType::UInt8, "output metadata and port order");
                expect(model.load_ms() >= 0, "load duration available");
                throws([&] { model.run(input, sizeof(input) - 1); }, "incorrect packed input");
                const auto& first = model.run(input, sizeof(input));
                expect(first[0] == std::vector<std::uint8_t>({11,12,13,14,15,16}), "output padding removed");
                expect(first[1] == std::vector<std::uint8_t>({128,255}), "unsigned raw bytes preserved");
                const auto* pointer = first[0].data();
                const auto& second = model.run(input, sizeof(input));
                expect(second[0].data() == pointer, "output allocation reused");
                expect(model.last_job_ms() >= 0, "job duration available");
            }
            clean();
        }
        const std::pair<Mode,const char*> failures[] = {
            {Mode::MissingDevice,"resource denied"}, {Mode::LoadFailure,"compiler rejected graph"},
            {Mode::WrongBackend,"different backend"}, {Mode::AllocateFailure,"no buffer memory"},
            {Mode::FloatOutput,"int8 or uint8"}, {Mode::BadPitch,"pitches overlap"},
            {Mode::OffsetOverflow,"beyond its allocation"}, {Mode::TruncatedBacking,"backing file size"},
            {Mode::UnknownPadding,"unspecified for a padded"}, {Mode::WrongRank,"tensor rank"},
            {Mode::BadLayout,"NHWC"}, {Mode::CreateJobFailure,"cannot create job"}
        };
        for (const auto& failure : failures) {
            mode = failure.first;
            throws([&] { face_lab::LarodModel model(path); }, failure.second);
            clean();
        }
        for (const auto failure : {Mode::JobFailure, Mode::DmaFailure}) {
            mode = failure;
            {
                face_lab::LarodModel model(path);
                throws([&] { model.run(input, sizeof(input)); }, failure == Mode::JobFailure ? "inference failed" : "DMA buffer access start");
                const auto before = calls;
                throws([&] { model.run(input, sizeof(input)); }, "session has failed");
                expect(calls == before, "poisoned session cannot run again");
            }
            clean();
        }
        unlink(path);
        mode = Mode::Good;
        throws([&] { face_lab::LarodModel model(path); }, "open detector model");
        clean();
        std::cout << assertions << " Larod lifecycle/transport assertions passed (fake service; no hardware claim).\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
