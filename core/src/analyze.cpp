#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "bundle.hpp"
#include "dense.hpp"
#include "photometric.hpp"
#include "render.hpp"

namespace stitchscan {

std::string version() { return "1.0.0"; }

AnalyzeResult analyze(const std::vector<InputImage>& inputs, const AnalyzeOptions& opt,
                      const std::string& alignmentPath, const std::string& previewPath,
                      const ProgressFn& progress) {
    AnalyzeResult res;
    const int n = (int)inputs.size();
    res.imagesTotal = n;
    auto cancelled = [&](double p, const char* stage) {
        if (progress && !progress(p, stage)) {
            res.error = "cancelled";
            return true;
        }
        return false;
    };
    if (n < 2) {
        res.error = "At least two photos are needed.";
        return res;
    }
    const int threads = resolveThreads(opt.threads);
    cv::setNumThreads(threads);

    // 1. load + features
    std::vector<RegImage> regs(n);
    for (int i = 0; i < n; ++i) {
        if (cancelled(0.35 * i / n, "Analyzing photos")) return res;
        std::string err;
        if (!loadRegImage(inputs[i], opt, regs[i], err)) {
            res.warnings.push_back(err);
            regs[i].ok = false;
        }
    }
    // relative sharpness weights
    std::vector<double> sh;
    for (auto& r : regs)
        if (r.ok) sh.push_back(r.sharpness);
    if (sh.size() < 2) {
        res.error = "At least two readable photos are needed.";
        return res;
    }
    std::vector<double> shs = sh;
    std::nth_element(shs.begin(), shs.begin() + shs.size() / 2, shs.end());
    double shMed = std::max(shs[shs.size() / 2], 1e-6);

    // 2. matching
    std::vector<PairMatch> pairs = matchImages(regs, inputs, opt, progress, 0.35, 0.5);
    if (progress && !progress(0.5, "Matching photos")) {
        res.error = "cancelled";
        return res;
    }

    // 3. geometry
    Alignment A;
    if (!solveGeometry(A, inputs, regs, pairs, opt, res, progress, 0.5, 0.7)) {
        if (res.error.empty()) res.error = "cancelled";
        return res;
    }
    for (int i = 0; i < n; ++i) {
        if (!regs[i].ok) continue;
        double rel = regs[i].sharpness / shMed;
        A.images[i].weight = std::clamp(std::sqrt(rel), 0.4, 1.3);
        if (rel < 0.35)
            A.warnings.push_back("Photo " + std::to_string(i + 1) + " looks blurry.");
    }

    cv::Rect2d bbox;
    double ppu;
    planeExtent(A, bbox, ppu);
    if (bbox.area() <= 0) {
        res.error = "Could not determine the scanned area.";
        return res;
    }

    // 4. relief and deghost mesh
    if (opt.meshDeghost) {
        if (cancelled(0.72, "Correcting paper waves")) return res;
        // Dense overlap matching in two rounds: large blocks catch big local
        // offsets (bent paper), then small blocks measured on top of that
        // mesh give the precision. Round 1 matches are replaced by round 2.
        const int mr = std::max(2, opt.meshRows), mc = std::max(2, opt.meshCols);
        int np = addOverlapPairs(A, pairs, 0.08);
        std::vector<size_t> base(pairs.size());
        for (size_t k = 0; k < pairs.size(); ++k) base[k] = pairs[k].pi.size();
        int nd1 = densifyMatches(A, regs, pairs, false, threads, 112);
        solveMesh(A, pairs, mr, mc, ppu);
        if (cancelled(0.75, "Correcting paper waves")) return res;
        for (size_t k = 0; k < pairs.size(); ++k) {
            pairs[k].pi.resize(base[k]);
            pairs[k].pj.resize(base[k]);
            if (pairs[k].ba.size() > base[k]) pairs[k].ba.resize(base[k]);
        }
        int nd2 = densifyMatches(A, regs, pairs, true, threads, 64);
        if (debugEnabled()) fprintf(stderr, "overlap pairs added: %d, dense matches: %d / %d\n", np, nd1, nd2);
        solveMesh(A, pairs, mr, mc, ppu);
    }
    {
        double ss = 0;
        long c = 0;
        for (auto& pm : pairs)
            if (pm.active)
                for (size_t k = 0; k < pm.pi.size(); ++k) {
                    double e = matchError(A, pm, k, opt.meshDeghost);
                    ss += e * e;
                    ++c;
                }
        res.rmsAfterMeshPx = c ? std::sqrt(ss / c) : 0;
    }

    // 5. photometric
    if (cancelled(0.78, "Balancing light")) return res;
    solvePhotometric(A, regs, opt, bbox);

    // 6. preview mosaic for illumination and layout
    if (cancelled(0.85, "Evening out lighting")) return res;
    const double pvMax = 1400;
    double pvPPU = std::min(ppu, pvMax / std::max(bbox.width, bbox.height));
    OutputFrame F0;
    F0.origin = bbox.tl();
    F0.theta = 0;
    F0.ppu = pvPPU;
    F0.width = std::max(1, (int)std::ceil(bbox.width * pvPPU));
    F0.height = std::max(1, (int)std::ceil(bbox.height * pvPPU));
    std::vector<SourceImage> smalls(n);
    std::vector<const SourceImage*> src(n, nullptr);
    for (int i = 0; i < n; ++i) {
        if (!A.images[i].used) continue;
        smalls[i].img = regs[i].small;
        smalls[i].scale = regs[i].smallScale;
        src[i] = &smalls[i];
    }
    BlendConfig bc;
    bc.glare = opt.glareRemoval;
    bc.interpolation = cv::INTER_LINEAR;
    bc.illumination = false;
    cv::Mat lin, cov;
    renderFrame(A, src, F0, bc, lin, cov, threads);
    if (debugEnabled()) {
        int nl = 0, nc = 0, pos = 0;
        for (int y = 0; y < lin.rows; ++y) for (int x = 0; x < lin.cols; ++x) {
            cv::Vec3f v = lin.at<cv::Vec3f>(y, x); float c = cov.at<float>(y, x);
            if (std::isnan(v[0]) || std::isnan(v[1])) { if (nl < 3) fprintf(stderr, "nan at %d,%d cov=%g\n", x, y, c); ++nl; }
            if (std::isnan(c) || std::isinf(c)) ++nc; if (c > 0) ++pos; }
        fprintf(stderr, "lin %dx%d nanLin=%d badCov=%d covered=%d\n", lin.cols, lin.rows, nl, nc, pos);
    }
    solveIllumination(A, lin, cov, F0.origin, pvPPU, opt.flattenIllumination);

    if (cancelled(0.92, "Detecting document")) return res;
    bc.illumination = true;
    renderFrame(A, src, F0, bc, lin, cov, threads);
    cv::Mat pv8;
    toneMap(A, ColorMode::TrueColor, lin, cov, pv8);
    solveLayout(A, pv8, cov, F0.origin, pvPPU, opt);
    A.layout.nativePPU = ppu;
    // physical scale from calibrated focus distances: the focused distance is
    // measured along the optical axis to the paper
    {
        std::vector<double> mpu;
        for (int i = 0; i < n; ++i) {
            const ImageModel& im = A.images[i];
            if (!im.used || inputs[i].focusDistanceM <= 0) continue;
            const Intrinsics& K = A.groups[im.group].K;
            cv::Matx33d R = im.R();
            cv::Point2d X;
            if (!backprojectSurface(K, R, im.t, A.height, {K.cx, K.cy}, X)) continue;
            // camera center
            cv::Vec3d C = -(R.t() * im.t);
            double d = cv::norm(cv::Vec3d(X.x, X.y, A.height.at(X.x, X.y)) - C);
            if (d > 0) mpu.push_back(inputs[i].focusDistanceM / d);
        }
        if (mpu.size() >= 2) {
            std::nth_element(mpu.begin(), mpu.begin() + mpu.size() / 2, mpu.end());
            A.layout.metersPerUnit = mpu[mpu.size() / 2];
        }
    }

    if (!saveAlignment(A, alignmentPath)) {
        res.error = "cannot write " + alignmentPath;
        return res;
    }

    if (!previewPath.empty()) {
        if (cancelled(0.96, "Creating preview")) return res;
        const Layout& L = A.layout;
        OutputFrame F;
        F.origin = L.origin;
        F.theta = L.theta;
        F.ppu = std::min(ppu, 1600.0 / std::max(L.width, L.height));
        F.width = std::max(1, (int)std::lround(L.width * F.ppu));
        F.height = std::max(1, (int)std::lround(L.height * F.ppu));
        renderFrame(A, src, F, bc, lin, cov, threads);
        toneMap(A, ColorMode::TrueColor, lin, cov, pv8);
        cv::imwrite(previewPath, pv8, {cv::IMWRITE_JPEG_QUALITY, 88});
    }

    res.documentFound = A.layout.documentFound;
    if (A.layout.metersPerUnit > 0) {
        res.widthMM = A.layout.width * A.layout.metersPerUnit * 1000;
        res.heightMM = A.layout.height * A.layout.metersPerUnit * 1000;
    }
    {
        // sanity: the mosaic cannot hold (much) more pixels than all photos together
        double inPx = 0;
        for (const auto& im : A.images)
            if (im.used) inPx += double(im.width) * im.height;
        if (A.layout.fullWidth * A.layout.fullHeight * ppu * ppu > 1.5 * inPx) {
            res.error = "The photos could not be aligned consistently. Please retake them with more overlap.";
            return res;
        }
    }
    res.nativeWidth = (int)std::lround(A.layout.width * ppu);
    res.nativeHeight = (int)std::lround(A.layout.height * ppu);
    for (auto& w : A.warnings) res.warnings.push_back(w);
    res.ok = true;
    if (progress) progress(1.0, "Done");
    return res;
}

}  // namespace stitchscan
