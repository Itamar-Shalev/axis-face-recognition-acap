// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#pragma once
#include "lab_runtime.hpp"

namespace face_lab {
// The caller serializes this against live inference. Models are temporary;
// uploading a portrait does not permanently double the camera's model memory.
FaceSample enroll_uploaded_photo(const std::string& jpeg, const Json& settings,
    const std::string& detector_model, const std::string& recognition_model);
}  // namespace face_lab
