// SPDX-License-Identifier: MIT
// Exercises the actual exec'd worker and supervisor protocol with the fake
// Larod C service from the lifecycle tests. No model/hardware accuracy claim.
#define main larod_lifecycle_fixture_main
#include "test_larod_model.cpp"
#undef main
#include "dlpu_process.hpp"
#include <thread>

int main(int argc, char** argv) {
    if (argc == 4 && std::string(argv[1]) == "--dlpu-worker")
        return face_lab::dlpu_worker_main(argv[2], static_cast<pid_t>(std::stol(argv[3])));
    try {
        char path[] = "/tmp/face-lab-worker-model-XXXXXX";
        int fd = mkstemp(path);
        expect(fd >= 0 && write(fd, "test", 4) == 4, "worker model fixture written");
        close(fd);
        // Use a high fd to avoid reuse by opendir, model opening or socketpair.
        fd = open("/dev/null", O_RDONLY);
        expect(fd >= 0, "inherited fixture opened");
        const int inherited = fcntl(fd, F_DUPFD, 100);
        close(fd);
        expect(inherited >= 100, "inherited fixture duplicated without CLOEXEC");
        setenv("FACE_LAB_TEST_INHERITED_FD", std::to_string(inherited).c_str(), 1);

        face_lab::DlpuProcess process;
        process.start("/proc/self/exe", path);
        nlohmann::json ready;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (ready.is_null() && std::chrono::steady_clock::now() < deadline) {
            ready = process.poll_ready();
            if (ready.is_null()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        expect(!ready.is_null(), "worker startup metadata received");
        expect(ready.at("backend") == "a9-dlpu-tflite", "worker reports the actual backend");
        expect(ready.at("input").at("shape") == nlohmann::json::array({1,2,2,3}), "input shape in protocol");
        expect(ready.at("input").at("dtype") == "int8" && ready.at("input").at("bytes") == 12,
               "input type/size in protocol");
        expect(ready.at("outputs").size() == 2 && ready.at("outputs")[1].at("dtype") == "uint8",
               "output port order/type in protocol");
        const std::vector<std::uint8_t> input{1,2,3,4,5,6,7,8,9,10,11,12};
        double job_ms = -1;
        const auto& output = process.infer(input, job_ms);
        expect(output.size() == 12, "four-byte timing header and eight packed output bytes");
        expect(std::vector<std::uint8_t>(output.begin() + 4, output.end()) ==
               std::vector<std::uint8_t>({11,12,13,14,15,16,128,255}), "worker strips padding and preserves output order");
        expect(job_ms >= 0, "actual job time reported separately");
        const auto& repeated = process.infer(input, job_ms);
        expect(repeated.size() == 12, "second real request uses same loaded model");
        throws([&] { process.infer(std::vector<std::uint8_t>(11), job_ms); }, "invalid input frame");
        process.stop();
        expect(!process.started(), "worker stopped/reaped after malformed request");
        unsetenv("FACE_LAB_TEST_INHERITED_FD");
        close(inherited);
        unlink(path);
        std::cout << assertions << " exec-worker integration assertions passed (fake service; no hardware claim).\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
