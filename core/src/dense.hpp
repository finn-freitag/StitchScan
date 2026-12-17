#pragma once

#include "registration.hpp"

namespace stitchscan {

// Adds dense block matches in the overlaps of all active pairs (see dense.cpp).
// The new matches are flagged ba = 0 (not for the bundle adjustment).
// withMesh: predict with the current deghost meshes (second round).
// blockSize: block edge in dense gray pixels; shifts up to ~30 % of it are found.
// Returns the number of matches added.
int densifyMatches(const Alignment& A, const std::vector<RegImage>& regs,
                   std::vector<PairMatch>& pairs, bool withMesh, int threads, int blockSize);

// Adds (match-less) pairs for all used images that overlap by at least
// minFraction of their area but were not matched by features, so the dense
// matching sees every overlap. Returns the number of pairs added.
int addOverlapPairs(const Alignment& A, std::vector<PairMatch>& pairs, double minFraction);

bool robustPhaseShift(const cv::Mat& a, const cv::Mat& b, const cv::Mat& win, double sigma,
                      cv::Point2d& d, double& peakRatio);

}  // namespace stitchscan
