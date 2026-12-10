// SPDX-License-Identifier: MIT
#include "dlpu_process.hpp"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <unistd.h>

using namespace face_lab;
using namespace face_lab::dlpu_ipc;
int checks = 0;
void expect(bool ok, const char* why) { ++checks; if (!ok) throw std::runtime_error(why); }
template<class F> void rejects(F action, const char* why) {
    bool rejected = false;
    try { action(); } catch (const std::exception&) { rejected = true; }
    expect(rejected, why);
}
int fixture(const std::string& scenario) {
    if (scenario == "error") {
        send_text(3, Type::Error, "DLPU unavailable in fixture", Clock::now() + std::chrono::seconds(1));
        return 0;
    }
    if (scenario == "oversize") {
        std::uint8_t header[12]{};
        put32(header, Magic); put32(header + 4, 1); put32(header + 8, MaxPayload + 1);
        send_all(3, header, 12, Clock::now() + std::chrono::seconds(1));
        return 0;
    }
    const auto ready = std::string("{\"backend\":\"a9-dlpu-tflite\",\"fixture\":true}");
    // Deliberate fragmented header/body validates incremental startup reads.
    std::uint8_t header[12]{};
    put32(header, Magic); put32(header + 4, 1); put32(header + 8, ready.size());
    for (const auto c : header) {
        send_all(3, &c, 1, Clock::now() + std::chrono::seconds(1));
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    send_all(3, reinterpret_cast<const std::uint8_t*>(ready.data()), ready.size(), Clock::now() + std::chrono::seconds(1));
    Reader request;
    request.receive(3, Clock::now() + std::chrono::seconds(5));
    if (scenario == "hang") { for (;;) pause(); }
    if (request.type() != Type::Input) return 2;
    std::vector<std::uint8_t> output(4 + request.body().size());
    put32(output.data(), 4321);
    std::copy(request.body().begin(), request.body().end(), output.begin() + 4);
    send_packet(3, Type::Output, output.data(), output.size(), Clock::now() + std::chrono::seconds(3));
    // Real process remains ready for more jobs; parent must be able to stop it.
    for (;;) pause();
}
nlohmann::json wait_ready(DlpuProcess& process) {
    const auto deadline = Clock::now() + std::chrono::seconds(2);
    for (;;) {
        auto ready = process.poll_ready();
        if (!ready.is_null()) return ready;
        if (Clock::now() > deadline) throw std::runtime_error("Fixture did not start");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
int main(int argc, char** argv) {
    try {
        if (argc == 4 && std::string(argv[1]) == "--dlpu-worker") return fixture(argv[2]);
        DlpuProcess process;
        rejects([&] { process.poll_ready(); }, "Cannot query unstarted process");
        process.start("/proc/self/exe", "echo");
        expect(wait_ready(process).at("fixture") == true, "Fragmented startup decoded");
        std::vector<std::uint8_t> input(640 * 384 * 3);
        for (std::size_t i = 0; i < input.size(); ++i) input[i] = (i * 47) % 256;
        double ms = 0;
        const auto& output = process.infer(input, ms);
        expect(ms == 4.321, "Measured worker duration decoded");
        expect(output.size() == input.size() + 4, "Large tensor size preserved");
        expect(std::equal(input.begin(), input.end(), output.begin() + 4), "Large tensor survives partial socket writes");
        process.stop();
        expect(!process.started(), "Stopped process state");
        process.stop();
        process.start("/proc/self/exe", "error");
        rejects([&] { wait_ready(process); }, "Load failure propagates");
        process.stop();
        process.start("/proc/self/exe", "oversize");
        rejects([&] { wait_ready(process); }, "Oversized packet rejected before allocation");
        process.stop();
        process.start("/proc/self/exe", "hang");
        wait_ready(process);
        const auto before = Clock::now();
        rejects([&] { process.infer({1, 2, 3}, ms); }, "Hung inference bounded");
        process.stop();
        expect(Clock::now() - before < std::chrono::seconds(5), "Hung worker killed and reaped promptly");
        rejects([&] { process.start("/nonexistent/face-lab", "echo"); }, "Spawn failure propagated");
        expect(!process.started(), "Failed spawn leaves no child");
        std::cout << checks << " DLPU process checks passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
