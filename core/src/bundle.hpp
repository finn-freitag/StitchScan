#pragma once

#include "registration.hpp"

namespace stitchscan {

// Builds camera groups, initial poses from chained homographies and runs the
// plane bundle adjustment. Returns false if fewer than two images connect.
bool solveGeometry(Alignment& A, const std::vector<InputImage>& inputs,
                   const std::vector<RegImage>& regs, std::vector<PairMatch>& pairs,
                   const AnalyzeOptions& opt, AnalyzeResult& res, const ProgressFn& progress,
                   double p0, double p1);

// Symmetric transfer error of one match in pixels (both directions, 4 values).
// Uses deghost meshes if present.
double matchError(const Alignment& A, const PairMatch& pm, size_t k, bool withMesh);

}  // namespace stitchscan
