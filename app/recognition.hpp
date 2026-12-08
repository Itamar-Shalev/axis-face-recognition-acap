// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#pragma once

#include "identity_decision.hpp"

#include <opencv2/core.hpp>
#include <opencv2/objdetect.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace facelab {

// SFace enrollment is local to the camera. This class does not save images,
// infer identities that were not enrolled, or perform liveness detection.
class FaceGallery {
public:
    FaceGallery(const std::string& model_path,
                const std::string& gallery_path,
                float threshold = 0.5F,
                float ambiguity_margin = 0.05F);

    RecognitionResult recognize(const cv::Mat& bgr, const cv::Mat& face_row);

    // Extract from a full-resolution aligned face, including before the first
    // person is enrolled. The GUI runtime owns gallery matching and persistence.
    std::vector<float> extract(const cv::Mat& bgr, const cv::Mat& face_row);

    bool enrolled() const noexcept { return !people_.empty(); }
    std::size_t peopleCount() const noexcept { return people_.size(); }
    std::size_t templateCount() const noexcept;

    // Call after replacing the gallery (or restart the application). Missing
    // files disable identification. An invalid replacement clears enrollment
    // before throwing, so revoked/invalid data never keeps recognizing people.
    void reload();

private:
    struct Person {
        std::string name;
        std::vector<cv::Mat> templates;
    };

    cv::Ptr<cv::FaceRecognizerSF> recognizer_;
    std::string gallery_path_;
    std::vector<Person> people_;
    std::size_t embedding_dimension_ = 0;
    float threshold_;
    float ambiguity_margin_;
};

}  // namespace facelab
