// SPDX-License-Identifier: MIT
#include "edge_pipeline.hpp"
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
namespace edge = face_lab::edge;
int checks = 0;
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
    ++checks;
}

void sources() {
    const std::vector<edge::Mode> advertised{
        {3840,2160,false}, {3840,2160,true}, {1920,1080,true}, {1280,720,false},
        {1280,720,false}, {4096,4096,false}, {3840,2161,true}, {641,401,true}, {0,0,false}
    };
    const auto modes = edge::candidates(advertised, "auto");
    check(modes.size() == 4 && modes[0].nv12 && !modes[1].nv12, "Auto prefers bounded low-bandwidth 4K");
    check(edge::names(modes) == std::vector<std::string>{"3840x2160","1920x1080","1280x720"},
          "Source list must not duplicate sizes or advertise malformed sizes");
    check(edge::candidates(advertised, "1920x1080").front().width == 1920, "Explicit 1080p");
    check(edge::candidates(advertised, "2560x1440").front().width == 1920, "Never upscale absent 1440p");
    check(edge::candidates({{1920,1080,true}}, "3840x2160").front().height == 1080, "No invented 4K");
    check(edge::candidates({}, "auto").empty(), "Unknown capabilities remain unknown");
    check(edge::bounded_mode({2160,3840,true}), "Portrait allowed");
    check(!edge::bounded_mode({~0U,~0U,false}), "Overflowing modes rejected");
}

void fps() {
    edge::RateControl control;
    check(control.configure("balanced", 30) == 5, "Start cautiously");
    for (int i = 0; i < 10; ++i) control.observe(50., 0);
    check(control.configure("balanced", 30) == 6, "Increase with headroom");
    for (int i = 0; i < 12; ++i) control.observe(300., 0);
    check(control.configure("balanced", 30) == 2, "Respond to measured processing time");
    for (int i = 0; i < 4; ++i) control.observe(10., 1);
    check(control.configure("balanced", 30) == 1, "Respond to dropped frames");
    for (int i = 0; i < 100; ++i) { control.configure("eco", 30); control.observe(1., 0); }
    check(control.configure("eco", 30) == 5, "Eco budget");
    check(control.configure("performance", 3) == 3, "Always obey the configured ceiling");
    for (int i = 0; i < 300; ++i) { control.configure("performance", 30); control.observe(1., 0); }
    check(control.configure("performance", 30) == 30, "Increase to full capacity with headroom");
    for (int i = 0; i < 100; ++i) { control.configure("custom", 23); control.observe(500., 20); }
    check(control.configure("custom", 23) == 23, "Manual rate stays fixed");
}

void zones() {
    using Json = nlohmann::json;
    const facelab::NormalizedBox b{.10F,.40F,.25F,.75F};
    Json zones = Json::array();
    check(edge::zone_for(b, zones).allow, "Empty zone set allows full frame");
    zones.push_back({{"mode","include"},{"name","entrance"},{"x",.5},{"y",0},{"w",.5},{"h",1}});
    check(!edge::zone_for(b, zones).allow, "Inclusion centre outside");
    zones.push_back({{"mode","include"},{"name","desk"},{"x",0},{"y",.3},{"w",.5},{"h",.6},{"min_face_pixels",100}});
    auto included = edge::zone_for(b, zones);
    check(included.allow && included.name == "desk" && included.min_size == 100, "Region name and minimum");
    zones.push_back({{"mode","exclude"},{"name","private"},{"x",.05},{"y",.35},{"w",.06},{"h",.15}});
    check(!edge::zone_for(b, zones).allow, "Exclusions win even on partial overlap");
}

void tiles() {
    const auto bottom_right = edge::tile(3840,2160,3);
    check(bottom_right.x == 1536 && bottom_right.y == 864 &&
          bottom_right.width == 2304 && bottom_right.height == 1296, "Overlapping bottom-right tile");
    const edge::FaceRow detection{100,80,60,80,115,105,145,105,130,120,120,140,140,140,.97F};
    auto cpu = detection;
    facelab::NormalizedBox box{};
    check(edge::map_row(cpu, bottom_right, 640,360,3840,2160,box), "CPU tile mapping");
    check(cpu[0] == 1896 && cpu[1] == 1152 && cpu[2] == 216 && cpu[3] == 288,
          "CPU scale and translation of face");
    check(cpu[4] == 1950 && cpu[5] == 1242 && cpu[12] == 2040 && cpu[13] == 1368,
          "CPU scale and translation of landmarks");
    auto dlpu = detection;
    check(edge::map_row(dlpu, bottom_right, 2304,1296,3840,2160,box) && dlpu[0] == 1636 &&
          dlpu[4] == 1651 && dlpu[13] == 1004 && dlpu[2] == 60, "DLPU coordinates translated exactly once");
    auto bad = detection;
    bad[0] = -10;
    check(!edge::map_row(bad, bottom_right, 640,360,3840,2160,box), "Truncated internal tile edge");
    bad = detection;
    bad[13] = std::numeric_limits<float>::quiet_NaN();
    check(!edge::map_row(bad, bottom_right, 640,360,3840,2160,box), "Malformed landmark");
    check(edge::iou(box,box) > .99F && edge::iou(box,{0,0,.1F,.1F}) == 0.F, "Tile duplicate suppression");
    const auto quality = edge::quality(detection, 180, 64, 200, 120, 50, false);
    check(quality > 90 && quality <= 100, "Frontal, clear, well-exposed face");
    check(edge::quality(detection, 80, 24, 60, 30, 10, false) < quality, "Poor quality ranks lower");
    check(edge::quality(detection, 80, 24, 60, 30, 10, true) >
          edge::quality(detection, 80, 24, 60, 30, 10, false), "IR adjusts brightness/contrast score");
}
}

int main() {
    try {
        sources(); fps(); zones(); tiles();
        std::cout << checks << " edge pipeline checks passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
