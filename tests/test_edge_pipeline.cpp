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

void uhd_windows() {
    const edge::Mode nv12{3840,2160,true};
    check(edge::sparse_source(nv12,true,false,false,false), "UHD single pass can sample NV12 directly");
    check(!edge::sparse_source({3840,2160,false},true,false,false,false), "RGB uses full conversion");
    check(!edge::sparse_source({1920,1080,true},true,false,false,false), "Other size uses full conversion");
    check(!edge::sparse_source(nv12,false,false,false,false), "CPU path uses full resolution");
    check(!edge::sparse_source(nv12,true,true,false,false), "Tiling requests full image");
    check(!edge::sparse_source(nv12,true,false,true,false), "Motion guard requests full image");
    check(!edge::sparse_source(nv12,true,false,false,true), "Preview requests full image");

    const edge::FaceRow face{100,80,60,80,115,105,145,105,130,120,120,140,140,140,.97F};
    const auto roi = edge::face_window(face,3840,2160);
    check(roi.x < 100 && roi.y < 80 && roi.x + roi.width > 160 && roi.y + roi.height > 160,
          "Window contains full face plus alignment context");
    check(((roi.x | roi.y | roi.width | roi.height) & 1) == 0, "Window is chroma-aligned");
    auto shifted = face;
    for (int i=0; i<14; i+=2) {
        if (i==2) continue;
        shifted[i] += 3678;
        shifted[i+1] += 1998;
    }
    const auto corner = edge::face_window(shifted,3840,2160);
    check(corner.x + corner.width == 3840 && corner.y + corner.height == 2160,
          "Corner window bounded at frame edge");
    shifted[4] = std::numeric_limits<float>::infinity();
    check(edge::face_window(shifted,3840,2160).width == 3840, "Invalid landmarks use full conversion");
    auto bad = face;
    std::fill(bad.begin()+4,bad.begin()+14,1.F);
    check(edge::face_window(bad,3840,2160).width == 3840, "Degenerate alignment uses full conversion");
    auto compact = face, full = face;
    facelab::NormalizedBox mapped{}, direct{};
    for (int i=0; i<14; ++i) full[i] *= 6;
    const edge::Region frame{0,0,3840,2160};
    check(edge::map_row(compact,frame,640,360,3840,2160,mapped) &&
          edge::map_row(full,frame,3840,2160,3840,2160,direct) && full==compact &&
          mapped.left==direct.left && mapped.bottom==direct.bottom, "UHD box and five landmarks unchanged");
}

void fps() {
    edge::RateControl control;
    check(control.configure("balanced", 30) == 5, "Start cautiously");
    const auto window = [&](double ms, int drops = 0) {
        const auto frames = std::max(2, control.configure("balanced", 30));
        for (int i = 0; i < frames; ++i) control.observe(ms, i == 0 ? drops : 0);
        return control.configure("balanced", 30);
    };
    check(window(50.) == 8, "Increase with measured headroom");
    check(window(300.) == 2, "Respond to measured processing time");
    check(window(10., 1) == 1, "Respond to dropped frames");
    check(window(10.) == 1, "Wait for one clean window after backoff");
    check(window(50.) == 4, "Recover after a transient load");
    for (int i = 0; i < 6; ++i) check(window(50.) <= 15, "Never exceed measured budget");
    check(control.configure("balanced", 30) == 15, "Recover to balanced rate");
    check(window(20., 1) == 15, "A rare drop suppresses an increase");
    check(window(20., 2) == 14 && window(20.) == 14, "Hold lower rate under intermittent pressure");
    check(window(20., 2) == 13 && window(20.) == 13, "Do not oscillate between adjacent windows");
    check(window(20.) == 16, "Resume after pressure subsides");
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
        sources(); uhd_windows(); fps(); zones(); tiles();
        std::cout << checks << " edge pipeline checks passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
