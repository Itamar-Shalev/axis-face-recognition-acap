/* Standalone, opt-in Larod diagnostic. Not part of the recognition EAP.
 *
 * Build inside the ACAP SDK environment:
 *   $CC -std=c11 -O2 -Wall -Wextra tools/larod_probe.c \
 *       $LDFLAGS $(pkg-config --cflags --libs liblarod) -o larod_probe
 *
 * No arguments: enumerate accessible devices only.
 * Explicit benchmark: ./larod_probe a9-dlpu-tflite candidate.tflite 30
 *
 * Input tensors contain zeros. Timings measure the model job, not accuracy,
 * video throughput, enrollment, tracking, or the full application pipeline.
 * No photographs, galleries, network clients, or persistent app changes.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <larod.h>
#include <linux/dma-buf.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_TENSORS 64u
#define MAX_TENSOR_BYTES (128u * 1024u * 1024u)
#define MAX_MODEL_BYTES (128u * 1024u * 1024u)
#define WARMUP_JOBS 3

static void json_string(const char *value) {
    putchar('"');
    if (value) {
        for (const unsigned char *p = (const unsigned char *)value; *p; ++p) {
            if (*p == '"' || *p == '\\') printf("\\%c", *p);
            else if (*p < 0x20) printf("\\u%04x", *p);
            else putchar(*p);
        }
    }
    putchar('"');
}

static double monotonic_ms(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return -1.0;
    return now.tv_sec * 1000.0 + now.tv_nsec / 1000000.0;
}

static int compare_double(const void *a, const void *b) {
    const double av = *(const double *)a;
    const double bv = *(const double *)b;
    return (av > bv) - (av < bv);
}

static void report_failure(const char *stage, const larodError *error) {
    printf("{\"status\":\"failed\",\"stage\":");
    json_string(stage);
    printf(",\"error\":");
    json_string(error ? error->msg : strerror(errno));
    if (error) printf(",\"larod_error_code\":%d", error->code);
    puts(",\"recognition_accuracy_verified\":false}");
}

static int report_tensor(larodTensor *tensor, larodError **error) {
    const larodTensorDims *dims = larodGetTensorDims(tensor, error);
    if (!dims || dims->len > LAROD_TENSOR_MAX_LEN) return 0;
    size_t size = 0;
    if (!larodGetTensorFdSize(tensor, &size, error)) return 0;
    larodTensorDataType type = larodGetTensorDataType(tensor, error);
    if (type == LAROD_TENSOR_DATA_TYPE_INVALID) return 0;
    printf("{\"shape\":[");
    for (size_t i = 0; i < dims->len; ++i) printf("%s%zu", i ? "," : "", dims->dims[i]);
    printf("],\"data_type_enum\":%d,\"buffer_bytes\":%zu}", type, size);
    return 1;
}

static int zero_input(larodTensor *tensor, larodError **error) {
    size_t size = 0;
    if (!larodGetTensorFdSize(tensor, &size, error)) return 0;
    int fd = larodGetTensorFd(tensor, error);
    if (fd < 0) return 0;
    int64_t offset = larodGetTensorFdOffset(tensor, error);
    if (offset < 0 || size == 0 || size > MAX_TENSOR_BYTES || (uint64_t)offset >= size) {
        errno = EOVERFLOW;
        return 0;
    }
    void *buffer = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (buffer == MAP_FAILED) return 0;
    uint32_t props = 0;
    if (!larodGetTensorFdProps(tensor, &props, error)) {
        munmap(buffer, size);
        return 0;
    }
    const int dma = (props & LAROD_FD_PROP_DMABUF) != 0;
    struct dma_buf_sync sync = {.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE};
    if (dma && ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync) != 0) {
        munmap(buffer, size);
        return 0;
    }
    memset((unsigned char *)buffer + offset, 0, size - (size_t)offset);
    sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE;
    if (dma && ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync) != 0) {
        munmap(buffer, size);
        return 0;
    }
    return munmap(buffer, size) == 0;
}

/* AllocModel* passes buffer descriptors to this process. As in AXIS's
 * vdo-larod example, release those descriptors separately from tensor handles.
 */
static void close_tensor_fds(larodTensor **tensors, size_t count) {
    for (size_t i = 0; tensors && i < count; ++i) {
        int fd = larodGetTensorFd(tensors[i], NULL);
        if (fd >= 0) close(fd);
    }
}

int main(int argc, char **argv) {
    int rc = 1;
    int model_fd = -1;
    long iterations = 30;
    larodConnection *connection = NULL;
    larodError *error = NULL;
    larodModel *model = NULL;
    larodJobRequest *job = NULL;
    larodTensor **inputs = NULL, **outputs = NULL;
    size_t input_count = 0, output_count = 0;
    double *durations = NULL;
    const char *stage = "arguments";

    if (argc != 1 && argc != 3 && argc != 4) {
        fprintf(stderr, "Usage: %s [BACKEND MODEL.tflite [ITERATIONS=30]]\n", argv[0]);
        return 2;
    }
    if (argc == 4) {
        char *end = NULL;
        errno = 0;
        iterations = strtol(argv[3], &end, 10);
        if (errno || !end || *end || iterations < 1 || iterations > 1000) {
            fprintf(stderr, "Iterations must be an integer between 1 and 1000.\n");
            return 2;
        }
    }
    stage = "connect";
    if (!larodConnect(&connection, &error)) goto fail;
    if (argc == 1) {
        size_t count = 0;
        stage = "list_devices";
        const larodDevice **devices = larodListDevices(connection, &count, &error);
        if (!devices) goto fail;
        puts("{\"status\":\"devices_listed\",\"model_loaded\":false,\"devices\":[");
        for (size_t i = 0; i < count; ++i) {
            const char *name = larodGetDeviceName(devices[i], &error);
            uint32_t instance = 0;
            if (!name || !larodGetDeviceInstance(devices[i], &instance, &error)) goto fail;
            printf("%s{\"name\":", i ? "," : "");
            json_string(name);
            printf(",\"instance\":%" PRIu32 "}", instance);
        }
        puts("],\"recognition_accuracy_verified\":false}");
        rc = 0;
        goto cleanup;
    }

    stage = "get_requested_backend";
    const larodDevice *device = larodGetDevice(connection, argv[1], 0, &error);
    if (!device) goto fail;
    stage = "open_model";
    model_fd = open(argv[2], O_RDONLY | O_CLOEXEC);
    if (model_fd < 0) goto fail;
    struct stat model_stat;
    if (fstat(model_fd, &model_stat) != 0) goto fail;
    if (!S_ISREG(model_stat.st_mode) || model_stat.st_size <= 0 ||
        (uint64_t)model_stat.st_size > MAX_MODEL_BYTES) {
        errno = EINVAL;
        goto fail;
    }
    fprintf(stderr, "Loading on requested backend %s. Initial device compilation can take minutes.\n", argv[1]);
    stage = "load_model";
    double started = monotonic_ms();
    model = larodLoadModel(connection, model_fd, device, LAROD_ACCESS_PRIVATE,
                           "face-model-diagnostic", NULL, &error);
    double load_ms = monotonic_ms() - started;
    if (!model) goto fail;
    const larodDevice *active_device = larodGetModelDevice(model, &error);
    if (!active_device) goto fail;
    const char *active_name = larodGetDeviceName(active_device, &error);
    if (!active_name) goto fail;
    if (strcmp(active_name, argv[1]) != 0) {
        errno = EPROTO;
        stage = "unexpected_backend_no_fallback_allowed";
        goto fail;
    }
    stage = "allocate_inputs";
    inputs = larodAllocModelInputs(connection, model, LAROD_FD_PROP_MAP, &input_count, NULL, &error);
    if (!inputs) goto fail;
    stage = "allocate_outputs";
    outputs = larodAllocModelOutputs(connection, model, 0, &output_count, NULL, &error);
    if (!outputs) goto fail;
    if (input_count == 0 || input_count > MAX_TENSORS || output_count > MAX_TENSORS) {
        errno = EOVERFLOW;
        goto fail;
    }
    stage = "initialize_synthetic_inputs";
    for (size_t i = 0; i < input_count; ++i) if (!zero_input(inputs[i], &error)) goto fail;
    stage = "create_job";
    job = larodCreateJobRequest(model, inputs, input_count, outputs, output_count, NULL, &error);
    if (!job) goto fail;
    durations = calloc((size_t)iterations, sizeof(*durations));
    if (!durations) goto fail;
    stage = "warmup_job";
    for (int i = 0; i < WARMUP_JOBS; ++i) if (!larodRunJob(connection, job, &error)) goto fail;
    stage = "measured_job";
    double sum = 0;
    for (long i = 0; i < iterations; ++i) {
        started = monotonic_ms();
        if (!larodRunJob(connection, job, &error)) goto fail;
        durations[i] = monotonic_ms() - started;
        if (durations[i] < 0 || !isfinite(durations[i])) {
            errno = EIO;
            stage = "monotonic_clock";
            goto fail;
        }
        sum += durations[i];
    }
    qsort(durations, (size_t)iterations, sizeof(*durations), compare_double);
    size_t p95 = (size_t)((iterations * 95 + 99) / 100 - 1);
    printf("{\"status\":\"model_jobs_completed\",\"backend_requested\":");
    json_string(argv[1]);
    printf(",\"backend_active\":");
    json_string(active_name);
    printf(",\"model_bytes\":%" PRIu64 ",\"load_ms\":%.3f,\"warmup_jobs\":%d,\"measured_jobs\":%ld,"
           "\"mean_job_ms\":%.3f,\"median_job_ms\":%.3f,\"p95_job_ms\":%.3f,\"inputs\":[",
           (uint64_t)model_stat.st_size, load_ms, WARMUP_JOBS, iterations,
           sum / iterations, durations[iterations / 2], durations[p95]);
    stage = "report_tensor_metadata";
    for (size_t i = 0; i < input_count; ++i) {
        if (i) putchar(',');
        if (!report_tensor(inputs[i], &error)) goto fail;
    }
    printf("],\"outputs\":[");
    for (size_t i = 0; i < output_count; ++i) {
        if (i) putchar(',');
        if (!report_tensor(outputs[i], &error)) goto fail;
    }
    puts("],\"input_data\":\"synthetic_zero_tensors\",\"recognition_accuracy_verified\":false,"
         "\"full_application_fps_measured\":false}");
    rc = 0;
    goto cleanup;
fail:
    report_failure(stage, error);
cleanup:
    free(durations);
    larodDestroyJobRequest(&job);
    close_tensor_fds(inputs, input_count);
    close_tensor_fds(outputs, output_count);
    if (inputs) larodDestroyTensors(connection, &inputs, input_count, NULL);
    if (outputs) larodDestroyTensors(connection, &outputs, output_count, NULL);
    larodDestroyModel(&model);
    if (model_fd >= 0) close(model_fd);
    if (connection) larodDisconnect(&connection, NULL);
    larodClearError(&error);
    return rc;
}
