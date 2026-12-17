// Internal data model shared by all pipeline stages.
#pragma once

#include <opencv2/calib3d.hpp>
#include <opencv2/core.hpp>

#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#include "stitchscan/stitchscan.hpp"

namespace stitchscan {

// ---------------------------------------------------------------- camera model
// The document is the plane Z = 0 in world coordinates. A camera maps a world
// point X to camera coordinates Xc = R X + t, normalizes, applies radial
// distortion and the pinhole intrinsics.

struct Intrinsics {
    double f = 1000, cx = 0, cy = 0, k1 = 0, k2 = 0;
};

inline cv::Matx33d rodrigues(const cv::Vec3d& r) {
    double th = std::sqrt(r.dot(r));
    if (th < 1e-12) {
        return cv::Matx33d(1, -r[2], r[1], r[2], 1, -r[0], -r[1], r[0], 1);
    }
    cv::Vec3d k = r / th;
    double c = std::cos(th), s = std::sin(th), v = 1 - c;
    return cv::Matx33d(k[0] * k[0] * v + c, k[0] * k[1] * v - k[2] * s, k[0] * k[2] * v + k[1] * s,
                       k[1] * k[0] * v + k[2] * s, k[1] * k[1] * v + c, k[1] * k[2] * v - k[0] * s,
                       k[2] * k[0] * v - k[1] * s, k[2] * k[1] * v + k[0] * s, k[2] * k[2] * v + c);
}

inline cv::Vec3d rotToVec(const cv::Matx33d& R) {
    cv::Mat r;
    cv::Rodrigues(cv::Mat(R), r);
    return cv::Vec3d(r.at<double>(0), r.at<double>(1), r.at<double>(2));
}

inline cv::Point2d distortN(const Intrinsics& K, double x, double y) {
    double r2 = x * x + y * y;
    double s = 1 + K.k1 * r2 + K.k2 * r2 * r2;
    return {x * s, y * s};
}

// Largest squared normalized radius up to which the radial distortion is
// monotonic (r * (1 + k1 r^2 + k2 r^4) still grows). Beyond it the polynomial
// folds back, so points far outside the field of view would land inside the
// photo again; such projections are invalid. Capped at ~63 degrees off axis.
inline double maxRadius2(const Intrinsics& K) {
    const double cap = 4.0;
    // d/dr [r (1 + k1 r^2 + k2 r^4)] = 1 + 3 k1 x + 5 k2 x^2, x = r^2
    double a = 5 * K.k2, b = 3 * K.k1;
    double lim = cap;
    if (std::abs(a) < 1e-15) {
        if (b < 0) lim = -1 / b;
    } else {
        double disc = b * b - 4 * a;
        if (disc >= 0) {
            double sq = std::sqrt(disc);
            double r1 = (-b - sq) / (2 * a), r2 = (-b + sq) / (2 * a);
            for (double r : {r1, r2})
                if (r > 0) lim = std::min(lim, r);
        }
    }
    // stay a bit inside the turning point where the mapping gets degenerate
    return std::min(cap, 0.9 * lim);
}

inline cv::Point2d undistortN(const Intrinsics& K, double xd, double yd) {
    double x = xd, y = yd;
    if (K.k1 == 0 && K.k2 == 0) return {x, y};
    for (int it = 0; it < 12; ++it) {
        double r2 = x * x + y * y;
        double s = 1 + K.k1 * r2 + K.k2 * r2 * r2;
        x = xd / s;
        y = yd / s;
    }
    return {x, y};
}

// world plane point -> pixel. Returns false if behind the camera.
inline bool projectPt(const Intrinsics& K, const cv::Matx33d& R, const cv::Vec3d& t, double X,
                      double Y, cv::Point2d& px) {
    double xc = R(0, 0) * X + R(0, 1) * Y + t[0];
    double yc = R(1, 0) * X + R(1, 1) * Y + t[1];
    double zc = R(2, 0) * X + R(2, 1) * Y + t[2];
    if (zc <= 1e-9) return false;
    double xn = xc / zc, yn = yc / zc;
    if (xn * xn + yn * yn > maxRadius2(K)) return false;
    cv::Point2d d = distortN(K, xn, yn);
    px.x = K.cx + K.f * d.x;
    px.y = K.cy + K.f * d.y;
    return true;
}

// world point (X, Y, Z) -> pixel.
inline bool projectPt3(const Intrinsics& K, const cv::Matx33d& R, const cv::Vec3d& t, double X,
                       double Y, double Z, cv::Point2d& px) {
    double xc = R(0, 0) * X + R(0, 1) * Y + R(0, 2) * Z + t[0];
    double yc = R(1, 0) * X + R(1, 1) * Y + R(1, 2) * Z + t[1];
    double zc = R(2, 0) * X + R(2, 1) * Y + R(2, 2) * Z + t[2];
    if (zc <= 1e-9) return false;
    double xn = xc / zc, yn = yc / zc;
    if (xn * xn + yn * yn > maxRadius2(K)) return false;
    cv::Point2d d = distortN(K, xn, yn);
    px.x = K.cx + K.f * d.x;
    px.y = K.cy + K.f * d.y;
    return true;
}

// Camera center and (unnormalized) world ray direction of a pixel.
inline void pixelRay(const Intrinsics& K, const cv::Matx33d& R, const cv::Vec3d& t,
                     const cv::Point2d& px, cv::Vec3d& C, cv::Vec3d& d) {
    cv::Point2d n = undistortN(K, (px.x - K.cx) / K.f, (px.y - K.cy) / K.f);
    C = cv::Vec3d(-(R(0, 0) * t[0] + R(1, 0) * t[1] + R(2, 0) * t[2]),
                  -(R(0, 1) * t[0] + R(1, 1) * t[1] + R(2, 1) * t[2]),
                  -(R(0, 2) * t[0] + R(1, 2) * t[1] + R(2, 2) * t[2]));
    d = cv::Vec3d(R(0, 0) * n.x + R(1, 0) * n.y + R(2, 0), R(0, 1) * n.x + R(1, 1) * n.y + R(2, 1),
                  R(0, 2) * n.x + R(1, 2) * n.y + R(2, 2));
}

// pixel -> world plane point. Returns false if the ray misses the plane.
inline bool backprojectPt(const Intrinsics& K, const cv::Matx33d& R, const cv::Vec3d& t,
                          const cv::Point2d& px, cv::Point2d& X) {
    cv::Point2d n = undistortN(K, (px.x - K.cx) / K.f, (px.y - K.cy) / K.f);
    // camera center C = -R^T t, ray direction d = R^T (n, 1)
    cv::Vec3d C(-(R(0, 0) * t[0] + R(1, 0) * t[1] + R(2, 0) * t[2]),
                -(R(0, 1) * t[0] + R(1, 1) * t[1] + R(2, 1) * t[2]),
                -(R(0, 2) * t[0] + R(1, 2) * t[1] + R(2, 2) * t[2]));
    cv::Vec3d d(R(0, 0) * n.x + R(1, 0) * n.y + R(2, 0), R(0, 1) * n.x + R(1, 1) * n.y + R(2, 1),
                R(0, 2) * n.x + R(1, 2) * n.y + R(2, 2));
    if (std::abs(d[2]) < 1e-12) return false;
    double s = -C[2] / d[2];
    if (s <= 0) return false;
    X.x = C[0] + s * d[0];
    X.y = C[1] + s * d[1];
    return true;
}

// ---------------------------------------------------------------- alignment

struct CameraGroup {
    int width = 0, height = 0;
    Intrinsics K;
    double f0 = 0;  // prior focal length
    double vig1 = 0, vig2 = 0;  // log vignetting: v1 r^2 + v2 r^4 (r normalized by half diagonal)
};

struct ImageModel {
    std::string path;
    int width = 0, height = 0;
    int group = 0;
    bool used = true;
    cv::Vec3d rvec, t;
    // Deghosting offsets in plane units, sampled on a regular grid over the
    // image (rows x cols nodes spanning the full image).
    cv::Mat meshX, meshY;  // CV_64F
    // Photometric: log gain = a[c] + b . gainBasis(u, v), u,v in [-1, 1]
    cv::Vec3d gainA;
    cv::Vec<double, 9> gainB;
    cv::Mat glare;          // CV_32F grid over the image: log excess brightness (>= 0)
    double weight = 1;      // sharpness based quality weight

    cv::Matx33d R() const { return rodrigues(rvec); }
};

struct Layout {
    // Output pixel p (at ppu pixels per unit) maps to plane point
    //   X = origin + Rot(theta) * (p / ppu)
    cv::Point2d origin;
    double theta = 0;
    double width = 0, height = 0;          // plane units
    // Same for the uncropped coverage
    cv::Point2d fullOrigin;
    double fullWidth = 0, fullHeight = 0;
    bool documentFound = false;
    double nativePPU = 1;                  // output pixels per plane unit at scale 1
    double metersPerUnit = 0;              // physical scale estimate, 0 = unknown
};

struct Illumination {
    bool valid = false;
    // log field per channel on a grid over the plane bounding box of the
    // (unrotated) coverage: cell (i, j) center = gridOrigin + (j, i) * cell
    cv::Point2d gridOrigin;
    double cell = 1;
    cv::Mat logField;                      // CV_32FC3
    cv::Vec3d paper{0.8, 0.8, 0.8};        // linear paper color (before flattening)
    double blackLevel = 0;                 // linear, for scan look
    double whiteLevel = 1;
};

// Relief of the paper (waves, creases, curl): height Z over the plane, on a
// regular grid. Rendering projects (X, Y, Z(X, Y)) so that the output is a
// true orthographic view and parallax between photos disappears.
struct HeightField {
    cv::Point2d origin;  // plane point of node (0, 0)
    double cell = 1;
    cv::Mat Z;           // CV_64F, rows x cols nodes
    bool valid() const { return !Z.empty(); }
    double at(double X, double Y) const {
        if (Z.empty()) return 0;
        double gx = std::min(std::max((X - origin.x) / cell, 0.0), Z.cols - 1.0);
        double gy = std::min(std::max((Y - origin.y) / cell, 0.0), Z.rows - 1.0);
        int x0 = std::min((int)gx, Z.cols - 2), y0 = std::min((int)gy, Z.rows - 2);
        double fx = gx - x0, fy = gy - y0;
        return (1 - fy) * ((1 - fx) * Z.at<double>(y0, x0) + fx * Z.at<double>(y0, x0 + 1)) +
               fy * ((1 - fx) * Z.at<double>(y0 + 1, x0) + fx * Z.at<double>(y0 + 1, x0 + 1));
    }
};

// pixel -> point on the paper surface (plane coordinates of the ray's
// intersection with Z = h(X, Y)), by fixed point iteration.
inline bool backprojectSurface(const Intrinsics& K, const cv::Matx33d& R, const cv::Vec3d& t,
                               const HeightField& hf, const cv::Point2d& px, cv::Point2d& X) {
    cv::Vec3d C, d;
    pixelRay(K, R, t, px, C, d);
    if (std::abs(d[2]) < 1e-12) return false;
    double z = 0;
    for (int it = 0; it < (hf.valid() ? 6 : 1); ++it) {
        double s = (z - C[2]) / d[2];
        if (s <= 0) return false;
        X.x = C[0] + s * d[0];
        X.y = C[1] + s * d[1];
        if (!hf.valid()) break;
        double zn = hf.at(X.x, X.y);
        if (std::abs(zn - z) < 1e-9) break;
        z = zn;
    }
    return true;
}

struct Alignment {
    HeightField height;
    std::vector<CameraGroup> groups;
    std::vector<ImageModel> images;
    Layout layout;
    Illumination illum;
    std::vector<std::string> warnings;
};

bool saveAlignment(const Alignment& a, const std::string& path);
bool loadAlignment(Alignment& a, const std::string& path);

// ---------------------------------------------------------------- helpers

inline double srgbToLinear(double v) {
    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}
inline double linearToSrgb(double v) {
    if (v <= 0) return 0;
    if (v >= 1) return 1;
    return v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
}

// Bilinear sample of a CV_64F/CV_32F grid spanning [0, w-1] x [0, h-1] of an image.
template <typename T>
inline double sampleGrid(const cv::Mat& g, double u, double v, double imgW, double imgH) {
    if (g.empty()) return 0;
    double gx = u / (imgW - 1) * (g.cols - 1);
    double gy = v / (imgH - 1) * (g.rows - 1);
    gx = std::min(std::max(gx, 0.0), g.cols - 1.0);
    gy = std::min(std::max(gy, 0.0), g.rows - 1.0);
    int x0 = std::min((int)gx, g.cols - 2 < 0 ? 0 : g.cols - 2);
    int y0 = std::min((int)gy, g.rows - 2 < 0 ? 0 : g.rows - 2);
    int x1 = std::min(x0 + 1, g.cols - 1), y1 = std::min(y0 + 1, g.rows - 1);
    double fx = gx - x0, fy = gy - y0;
    return (1 - fy) * ((1 - fx) * g.at<T>(y0, x0) + fx * g.at<T>(y0, x1)) +
           fy * ((1 - fx) * g.at<T>(y1, x0) + fx * g.at<T>(y1, x1));
}

// Pixel -> source image pixel for rendering, including deghost offsets.
inline bool planeToImage(const Alignment& A, int i, const cv::Matx33d& R, double X, double Y,
                         cv::Point2d& px) {
    const ImageModel& im = A.images[i];
    const Intrinsics& K = A.groups[im.group].K;
    double Z = A.height.at(X, Y);
    if (!projectPt3(K, R, im.t, X, Y, Z, px)) return false;
    if (!im.meshX.empty()) {
        double dx = sampleGrid<double>(im.meshX, px.x, px.y, im.width, im.height);
        double dy = sampleGrid<double>(im.meshY, px.x, px.y, im.width, im.height);
        if (!projectPt3(K, R, im.t, X - dx, Y - dy, Z, px)) return false;
    }
    return true;
}

constexpr int kGainTerms = 9;
inline void gainBasis(double u, double v, double* phi) {
    phi[0] = u;
    phi[1] = v;
    phi[2] = u * u;
    phi[3] = u * v;
    phi[4] = v * v;
    phi[5] = u * u * u;
    phi[6] = u * u * v;
    phi[7] = u * v * v;
    phi[8] = v * v * v;
}

inline double logGain(const ImageModel& im, const CameraGroup& g, int c, double px, double py) {
    px = std::min(std::max(px, 0.0), im.width - 1.0);
    py = std::min(std::max(py, 0.0), im.height - 1.0);
    double u = px / (im.width - 1) * 2 - 1, v = py / (im.height - 1) * 2 - 1;
    double phi[kGainTerms];
    gainBasis(u, v, phi);
    double hx = (px - g.K.cx), hy = (py - g.K.cy);
    double hd2 = 0.25 * (double(im.width) * im.width + double(im.height) * im.height);
    double r2 = (hx * hx + hy * hy) / hd2;
    double s = im.gainA[c] + g.vig1 * r2 + g.vig2 * r2 * r2;
    for (int k = 0; k < kGainTerms; ++k) s += im.gainB[k] * phi[k];
    return s;
}

int resolveThreads(int t);

bool writeTilePyramid(const cv::Mat& img, const std::string& path, int tileSize, int quality,
                      int threads, std::string& err);

inline bool debugEnabled() {
    const char* v = std::getenv("SS_DEBUG");
    return v && *v && *v != '0';
}

}  // namespace stitchscan
