#pragma once

#include <opencv2/core.hpp>

#include "model.hpp"

namespace stitchscan {

// A source image as stored in memory. Pixel p of `img` corresponds to full
// resolution pixel (p + 0.5) * scale - 0.5.
struct SourceImage {
    cv::Mat img;  // CV_8UC3 (sRGB) or CV_32FC3 (linear)
    double scale = 1;
};

// Output pixel p -> plane point origin + Rot(theta) * (p / ppu)
struct OutputFrame {
    cv::Point2d origin;
    double theta = 0;
    double ppu = 1;
    int width = 0, height = 0;
    cv::Point2d toPlane(double x, double y) const {
        double c = std::cos(theta), s = std::sin(theta);
        double a = x / ppu, b = y / ppu;
        return {origin.x + c * a - s * b, origin.y + s * a + c * b};
    }
    cv::Point2d fromPlane(double X, double Y) const {
        double c = std::cos(theta), s = std::sin(theta);
        double a = X - origin.x, b = Y - origin.y;
        return {(c * a + s * b) * ppu, (-s * a + c * b) * ppu};
    }
};

struct BlendConfig {
    bool gains = true;
    bool glare = true;
    bool illumination = false;   // divide by world illumination field
    double power = 6;            // blending sharpness
    double softMin = 6;          // prefer darker views (glare is additive): weight *= L^-softMin
    int interpolation = 2;       // cv::INTER_CUBIC
    bool consensus = true;       // where views disagree locally, use only the reference view
};

// Output-pixel bounding box of each used image (empty rect if not visible).
std::vector<cv::Rect> footprints(const Alignment& A, const OutputFrame& F);

// Renders one tile in linear light. `lin` receives CV_32FC3 (weighted mean),
// `cov` CV_32F total blend weight (0 = not covered).
void renderTile(const Alignment& A, const std::vector<const SourceImage*>& src,
                const std::vector<cv::Rect>& fps, const OutputFrame& F, const cv::Rect& tile,
                const BlendConfig& cfg, cv::Mat& lin, cv::Mat& cov);

// Linear-light to 8-bit sRGB with the selected color mode. Pixels with cov==0
// get the fill color.
void toneMap(const Alignment& A, ColorMode mode, const cv::Mat& lin, const cv::Mat& cov,
             cv::Mat& out8);

// Full-frame render from in-memory sources (used for previews).
void renderFrame(const Alignment& A, const std::vector<const SourceImage*>& src,
                 const OutputFrame& F, const BlendConfig& cfg, cv::Mat& lin, cv::Mat& cov,
                 int threads);

// Plane bounding box of all used images and native pixels per plane unit.
void planeExtent(const Alignment& A, cv::Rect2d& bbox, double& nativePPU);

}  // namespace stitchscan
