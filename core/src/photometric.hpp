#pragma once

#include "registration.hpp"

namespace stitchscan {

void solvePhotometric(Alignment& A, const std::vector<RegImage>& regs, const AnalyzeOptions& opt,
                      const cv::Rect2d& bbox);

void solveIllumination(Alignment& A, const cv::Mat& lin, const cv::Mat& cov,
                       const cv::Point2d& previewOrigin, double previewPPU, bool flatten);

void solveHeight(Alignment& A, const std::vector<PairMatch>& pairs);
void solveMesh(Alignment& A, const std::vector<PairMatch>& pairs, int rows, int cols, double ppu);

// Straightening and document crop from a flattened 8-bit preview.
void solveLayout(Alignment& A, const cv::Mat& preview8, const cv::Mat& cov,
                 const cv::Point2d& previewOrigin, double previewPPU, const AnalyzeOptions& opt);

}  // namespace stitchscan
