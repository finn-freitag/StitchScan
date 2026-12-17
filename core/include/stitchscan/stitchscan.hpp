// StitchScan core: stitches many overlapping photos of a flat surface into one
// geometrically rectified, evenly lit high resolution image.
//
// Pipeline:
//   analyze()  – features, matching, plane bundle adjustment (camera poses,
//                focal length, lens distortion), mesh deghosting, photometric
//                model (gains, vignetting, glare, world illumination) and
//                layout (straightening, document crop). Writes alignment file
//                and a quick preview.
//   render()   – renders the full resolution result from an alignment file.
//                Can be called repeatedly with different options (color
//                mode, resolution, format) without re-aligning.
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace stitchscan {

// Returns false to request cancellation.
using ProgressFn = std::function<bool(double fraction, const std::string& stage)>;

struct InputImage {
    std::string path;
    double focal35 = 0;      // 35mm-equivalent focal length (EXIF), 0 = unknown
    double focalPx = 0;      // focal length in pixels of the stored image, 0 = unknown
    int gridRow = -1;        // capture grid position, -1 = unknown
    int gridCol = -1;
    int sequence = -1;       // capture order, -1 = unknown
    double focusDistanceM = 0;  // calibrated focus distance in meters (Camera2), 0 = unknown
};

struct AnalyzeOptions {
    int registrationMaxDim = 2400;     // feature detection resolution
    int maxFeatures = 6000;            // per image
    bool estimateDistortion = true;    // radial lens distortion k1,k2
    bool estimateFocal = true;
    bool estimateRelief = true;        // 3D shape of non-flat paper (waves, creases)
    bool meshDeghost = true;           // local deformation for non-flat paper
    int meshCols = 24, meshRows = 18;
    bool glareRemoval = true;
    bool flattenIllumination = true;
    bool autoCrop = true;              // crop to detected document rectangle
    bool autoStraighten = true;
    int threads = 0;                   // 0 = auto
};

enum class ColorMode { TrueColor = 0, ScanLook = 1 };

struct RenderOptions {
    ColorMode colorMode = ColorMode::TrueColor;
    double scale = 1.0;                // relative to native camera resolution
    double maxMegapixels = 0;          // 0 = unlimited
    int rotate90 = 0;                  // extra clockwise rotation in 90° steps
    bool crop = true;                  // use document crop (if one was found)
    int jpegQuality = 93;
    std::string outPath;               // .jpg / .jpeg / .png
    std::string previewPath;           // optional small preview .jpg
    std::string tilesPath;             // optional tile pyramid pack for deep zoom viewers
    int previewMaxDim = 1600;
    size_t cacheBytes = 512ull << 20;  // source image cache budget
    bool sharpen = true;               // mild unsharp mask (scan look only)
    int threads = 0;
    // Physical scale override: known width of the output (after rotation) in
    // millimeters. 0 = use the estimate from focus distances (if any).
    double knownWidthMM = 0;
};

struct AnalyzeResult {
    bool ok = false;
    std::string error;
    std::vector<std::string> warnings;
    int imagesUsed = 0, imagesTotal = 0;
    double rmsReprojPx = 0;            // after bundle adjustment
    double rmsAfterMeshPx = 0;
    double focalPx = 0, k1 = 0, k2 = 0;
    bool documentFound = false;
    int nativeWidth = 0, nativeHeight = 0;  // output size at scale 1.0
    double widthMM = 0, heightMM = 0;       // physical size of the output, 0 = unknown
};

struct RenderResult {
    bool ok = false;
    std::string error;
    int width = 0, height = 0;
    double pixelsPerUnit = 0;          // output pixels per plane unit
    double dpi = 0;                    // physical resolution, 0 = unknown scale
};

AnalyzeResult analyze(const std::vector<InputImage>& images, const AnalyzeOptions& opt,
                      const std::string& alignmentPath, const std::string& previewPath,
                      const ProgressFn& progress = {});

RenderResult render(const std::string& alignmentPath, const RenderOptions& opt,
                    const ProgressFn& progress = {});

// Tile pyramid pack ("SSTP") of a rendered result for fast deep zoom viewing:
// 512 px JPEG tiles at full resolution and every power-of-two downscale, in
// one file with an offset table (format in src/tiles.cpp). Written by
// render() when RenderOptions::tilesPath is set; this builds it from an
// existing result image file.
bool makeTilePyramid(const std::string& imagePath, const std::string& tilesPath, std::string& err);

// Helpers shared with the app's live capture guidance.
// Estimates the motion between a keyframe and the current preview frame
// (both 8-bit grayscale, same size). Returns false if tracking failed.
struct TrackResult {
    double dx = 0, dy = 0;       // translation of the frame center, in frame widths/heights
    double scale = 1;            // >1: current frame shows less area (closer)
    double overlap = 0;          // fraction of the keyframe area still visible
    int inliers = 0;
};
class Tracker {
public:
    Tracker();
    ~Tracker();
    void setKeyframe(const unsigned char* gray, int w, int h, int stride);
    bool track(const unsigned char* gray, int w, int h, int stride, TrackResult& out);
    bool hasKeyframe() const;
private:
    struct Impl;
    Impl* d;
};

// Variance of Laplacian based sharpness of a grayscale frame (higher = sharper).
double sharpness(const unsigned char* gray, int w, int h, int stride);

std::string version();

}  // namespace stitchscan
