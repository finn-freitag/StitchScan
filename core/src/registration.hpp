#pragma once

#include <opencv2/core.hpp>
#include <opencv2/features2d.hpp>

#include "model.hpp"

namespace stitchscan {

struct RegImage {
    int width = 0, height = 0;   // full resolution (orientation applied)
    double regScale = 1;          // full = reg * regScale
    double coarseScale = 1;
    std::vector<cv::Point2f> pts; // fine keypoints in full resolution pixels
    cv::Mat desc;                 // RootSIFT, CV_32F
    std::vector<cv::Point2f> cpts; // coarse keypoints (robust pair matching)
    cv::Mat cdesc;
    cv::Mat small;                // CV_32FC3 linear RGB(BGR order), max dim ~640
    double smallScale = 1;        // full = small * smallScale
    cv::Mat dense;                // CV_8U gray, max dim ~1600, for dense overlap matching
    double denseScale = 1;        // full = dense * denseScale
    double sharpness = 0;
    bool ok = false;
};

struct PairMatch {
    int i = 0, j = 0;
    std::vector<cv::Point2d> pi, pj;  // full resolution pixels
    std::vector<char> ba;             // used by the bundle adjustment (else parallax/outlier)
    cv::Matx33d H;                    // maps i -> j (full res)
    int inliers = 0;
    bool active = true;
};

bool loadRegImage(const InputImage& in, const AnalyzeOptions& opt, RegImage& out,
                  std::string& err);

std::vector<PairMatch> matchImages(const std::vector<RegImage>& regs,
                                   const std::vector<InputImage>& inputs,
                                   const AnalyzeOptions& opt, const ProgressFn& progress,
                                   double p0, double p1);

}  // namespace stitchscan
