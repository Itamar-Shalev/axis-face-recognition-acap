// Test-only Larod C API subset. NOT a target SDK header or an ABI substitute.
// Target cross-compilation must use the SDK's actual <larod.h> and liblarod.
#pragma once
#include <cstddef>
#include <cstdint>

extern "C" {
#define LAROD_TENSOR_MAX_LEN 12
#define LAROD_FD_PROP_READWRITE (UINT32_C(1) << 0)
#define LAROD_FD_PROP_MAP (UINT32_C(1) << 1)
#define LAROD_FD_PROP_DMABUF (UINT32_C(1) << 2)
typedef enum { LAROD_ACCESS_INVALID, LAROD_ACCESS_PRIVATE, LAROD_ACCESS_PUBLIC } larodAccess;
typedef enum { LAROD_ERROR_NONE = 0, LAROD_ERROR_JOB = -1, LAROD_ERROR_LOAD_MODEL = -2,
               LAROD_ERROR_PERMISSION = -5 } larodErrorCode;
typedef enum { LAROD_TENSOR_DATA_TYPE_INVALID, LAROD_TENSOR_DATA_TYPE_UNSPECIFIED,
               LAROD_TENSOR_DATA_TYPE_BOOL, LAROD_TENSOR_DATA_TYPE_UINT8,
               LAROD_TENSOR_DATA_TYPE_INT8, LAROD_TENSOR_DATA_TYPE_UINT16,
               LAROD_TENSOR_DATA_TYPE_INT16, LAROD_TENSOR_DATA_TYPE_UINT32,
               LAROD_TENSOR_DATA_TYPE_INT32, LAROD_TENSOR_DATA_TYPE_UINT64,
               LAROD_TENSOR_DATA_TYPE_INT64, LAROD_TENSOR_DATA_TYPE_FLOAT16,
               LAROD_TENSOR_DATA_TYPE_FLOAT32 } larodTensorDataType;
typedef enum { LAROD_TENSOR_LAYOUT_INVALID, LAROD_TENSOR_LAYOUT_UNSPECIFIED,
               LAROD_TENSOR_LAYOUT_NHWC, LAROD_TENSOR_LAYOUT_NCHW,
               LAROD_TENSOR_LAYOUT_420SP } larodTensorLayout;
typedef struct { larodErrorCode code; const char* msg; } larodError;
typedef struct { std::size_t dims[LAROD_TENSOR_MAX_LEN]; std::size_t len; } larodTensorDims;
typedef struct { std::size_t pitches[LAROD_TENSOR_MAX_LEN]; std::size_t len; } larodTensorPitches;
typedef struct larodDevice larodDevice;
typedef struct larodConnection larodConnection;
typedef struct larodModel larodModel;
typedef struct larodTensor larodTensor;
typedef struct larodMap larodMap;
typedef struct larodJobRequest larodJobRequest;
void larodClearError(larodError**);
bool larodConnect(larodConnection**, larodError**);
bool larodDisconnect(larodConnection**, larodError**);
const larodDevice* larodGetDevice(const larodConnection*, const char*, std::uint32_t, larodError**);
const char* larodGetDeviceName(const larodDevice*, larodError**);
larodModel* larodLoadModel(larodConnection*, int, const larodDevice*, larodAccess, const char*, const larodMap*, larodError**);
void larodDestroyModel(larodModel**);
const larodDevice* larodGetModelDevice(const larodModel*, larodError**);
std::size_t larodGetModelNumInputs(const larodModel*, larodError**);
std::size_t larodGetModelNumOutputs(const larodModel*, larodError**);
larodTensor** larodAllocModelInputs(larodConnection*, const larodModel*, std::uint32_t, std::size_t*, larodMap*, larodError**);
larodTensor** larodAllocModelOutputs(larodConnection*, const larodModel*, std::uint32_t, std::size_t*, larodMap*, larodError**);
bool larodDestroyTensors(larodConnection*, larodTensor***, std::size_t, larodError**);
const larodTensorDims* larodGetTensorDims(const larodTensor*, larodError**);
const larodTensorPitches* larodGetTensorPitches(const larodTensor*, larodError**);
larodTensorDataType larodGetTensorDataType(const larodTensor*, larodError**);
larodTensorLayout larodGetTensorLayout(const larodTensor*, larodError**);
const char* larodGetTensorName(const larodTensor*, larodError**);
bool larodGetTensorFdSize(const larodTensor*, std::size_t*, larodError**);
std::int64_t larodGetTensorFdOffset(const larodTensor*, larodError**);
int larodGetTensorFd(const larodTensor*, larodError**);
bool larodGetTensorFdProps(const larodTensor*, std::uint32_t*, larodError**);
larodJobRequest* larodCreateJobRequest(const larodModel*, larodTensor**, std::size_t,
                                      larodTensor**, std::size_t, larodMap*, larodError**);
void larodDestroyJobRequest(larodJobRequest**);
bool larodRunJob(larodConnection*, const larodJobRequest*, larodError**);
}
