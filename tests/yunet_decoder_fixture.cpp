// SPDX-License-Identifier: MIT
// Host-only byte-tensor fixture for independent Python/OpenCV parity checks.
#include "../app/yunet_tensor_decoder.hpp"
#include <iostream>

int main() {
    try {
        nlohmann::json input;
        std::cin >> input;
        const auto contract = face_lab::yunet::parse_contract(input.at("contract"), true);
        const auto bytes = input.at("outputs").get<std::vector<std::vector<std::uint8_t>>>();
        std::vector<face_lab::yunet::ByteView> views;
        for (const auto& b : bytes) views.push_back({b.data(), b.size()});
        const auto transform = face_lab::yunet::make_transform(input.at("width").get<int>(), input.at("height").get<int>());
        const auto faces = face_lab::yunet::decode(contract, views, transform, input.at("score").get<float>(),
                                                  input.at("nms").get<float>(), input.at("top_k").get<int>());
        std::cout << nlohmann::json(faces).dump() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
