// Dense correspondences in photo overlaps for local deghosting.
//
// Feature matches are sparse (and come from downscaled images), so the
// deghost mesh cannot follow tight bends of the paper: text there shows
// twice. Here every overlapping pair is compared densely: photo j is warped
// into photo i's frame with the current model, then the remaining local shift
// is measured block by block (phase correlation) wherever the block has 2D
// structure (text, line crossings). Each measurement becomes a match that
// only the mesh (not the bundle adjustment) uses.
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>

#include "dense.hpp"

namespace stitchscan {

namespace {

// gray pixel <-> full resolution pixel
inline cv::Point2d toFull(const cv::Point2d& g, double s) {
    return {(g.x + 0.5) * s - 0.5, (g.y + 0.5) * s - 0.5};
}
inline cv::Point2d toGray(const cv::Point2d& f, double s) {
    return {(f.x + 0.5) / s - 0.5, (f.y + 0.5) / s - 0.5};
}

// full res pixel of image a -> full res pixel of image b through the surface
// model, optionally including the current deghost meshes
bool transfer(const Alignment& A, int a, int b, const cv::Point2d& ua, bool mesh, cv::Point2d& ub) {
    const ImageModel& ia = A.images[a];
    const Intrinsics& Ka = A.groups[ia.group].K;
    cv::Matx33d Ra = ia.R();
    cv::Point2d X;
    if (!backprojectSurface(Ka, Ra, ia.t, A.height, ua, X)) return false;
    if (mesh && !ia.meshX.empty()) {
        X.x += sampleGrid<double>(ia.meshX, ua.x, ua.y, ia.width, ia.height);
        X.y += sampleGrid<double>(ia.meshY, ua.x, ua.y, ia.width, ia.height);
    }
    if (mesh) return planeToImage(A, b, A.images[b].R(), X.x, X.y, ub);
    const ImageModel& ib = A.images[b];
    return projectPt3(A.groups[ib.group].K, ib.R(), ib.t, X.x, X.y, A.height.at(X.x, X.y), ub);
}

}  // namespace

int addOverlapPairs(const Alignment& A, std::vector<PairMatch>& pairs, double minFraction) {
    const int n = (int)A.images.size();
    std::vector<std::vector<char>> have(n, std::vector<char>(n, 0));
    for (auto& pm : pairs)
        if (pm.active) have[pm.i][pm.j] = have[pm.j][pm.i] = 1;
    int added = 0;
    for (int a = 0; a < n; ++a) {
        if (!A.images[a].used) continue;
        const ImageModel& ia = A.images[a];
        for (int b = a + 1; b < n; ++b) {
            if (!A.images[b].used || have[a][b]) continue;
            const ImageModel& ib = A.images[b];
            const int G = 12;
            int inside = 0;
            for (int y = 0; y < G; ++y)
                for (int x = 0; x < G; ++x) {
                    cv::Point2d ua((x + 0.5) / G * ia.width, (y + 0.5) / G * ia.height), ub;
                    if (transfer(A, a, b, ua, false, ub) && ub.x >= 0 && ub.y >= 0 && ub.x < ib.width &&
                        ub.y < ib.height)
                        ++inside;
                }
            if (inside < minFraction * G * G) continue;
            PairMatch pm;
            pm.i = a;
            pm.j = b;
            pm.active = true;
            pairs.push_back(pm);
            ++added;
        }
    }
    return added;
}

// Phase correlation with a prior towards small shifts and a uniqueness test.
// Returns false for ambiguous blocks (repeating text lines, hatching, dot
// grids), whose strongest peak may be a neighbouring repetition. On success
// `d` is the shift of the content of `a` within `b` (a at c is b at c + d).
bool robustPhaseShift(const cv::Mat& a, const cv::Mat& b, const cv::Mat& win, double sigma,
                      cv::Point2d& d, double& peakRatio) {
    cv::Mat fa, fb, A, Bf, Rr;
    cv::multiply(a, win, fa);
    cv::multiply(b, win, fb);
    fa -= cv::mean(fa)[0] * win;
    fb -= cv::mean(fb)[0] * win;
    cv::dft(fa, A, cv::DFT_COMPLEX_OUTPUT);
    cv::dft(fb, Bf, cv::DFT_COMPLEX_OUTPUT);
    cv::mulSpectrums(Bf, A, Rr, 0, true);  // B * conj(A): peak at +d
    // normalize to unit magnitude
    for (int y = 0; y < Rr.rows; ++y) {
        cv::Vec2f* p = Rr.ptr<cv::Vec2f>(y);
        for (int x = 0; x < Rr.cols; ++x) {
            float m = std::sqrt(p[x][0] * p[x][0] + p[x][1] * p[x][1]) + 1e-6f;
            p[x] /= m;
        }
    }
    cv::Mat r;
    cv::idft(Rr, r, cv::DFT_REAL_OUTPUT | cv::DFT_SCALE);
    const int W = r.cols, H = r.rows;
    auto at = [&](int x, int y) { return r.at<float>((y + H) % H, (x + W) % W); };
    // best peak under the prior, and the strongest other local maximum
    int bx = 0, by = 0;
    double bw = -1e30;
    for (int y = -H / 2; y < H / 2; ++y)
        for (int x = -W / 2; x < W / 2; ++x) {
            double v = at(x, y);
            double w = v * std::exp(-(x * x + y * y) / (2 * sigma * sigma));
            if (w > bw) {
                bw = w;
                bx = x;
                by = y;
            }
        }
    const double best = at(bx, by);
    if (best <= 0) return false;
    double second = 0;
    for (int y = -H / 2; y < H / 2; ++y)
        for (int x = -W / 2; x < W / 2; ++x) {
            if (std::abs(x - bx) <= 3 && std::abs(y - by) <= 3) continue;
            double v = at(x, y);
            if (v <= second) continue;
            if (v >= at(x - 1, y) && v >= at(x + 1, y) && v >= at(x, y - 1) && v >= at(x, y + 1)) second = v;
        }
    peakRatio = second > 0 ? best / second : 1e9;
    // sub-pixel: parabola through the neighbours
    auto sub = [](double l, double c, double rr) {
        double den = l - 2 * c + rr;
        return std::abs(den) > 1e-9 ? std::clamp(0.5 * (l - rr) / den, -0.5, 0.5) : 0.0;
    };
    d.x = bx + sub(at(bx - 1, by), best, at(bx + 1, by));
    d.y = by + sub(at(bx, by - 1), best, at(bx, by + 1));
    return true;
}

int densifyMatches(const Alignment& A, const std::vector<RegImage>& regs,
                   std::vector<PairMatch>& pairs, bool withMesh, int threads, int B) {
    const int step = std::max(24, B * 5 / 8);  // block spacing
    std::atomic<int> total{0};
    std::vector<int> act;
    for (int k = 0; k < (int)pairs.size(); ++k)
        if (pairs[k].active) act.push_back(k);
    cv::parallel_for_(
        cv::Range(0, (int)act.size()),
        [&](const cv::Range& rg) {
            cv::Mat win;
            cv::createHanningWindow(win, cv::Size(B, B), CV_32F);
            for (int q = rg.start; q < rg.end; ++q) {
                PairMatch& pm = pairs[act[q]];
                const int a = pm.i, b = pm.j;
                if (!A.images[a].used || !A.images[b].used) continue;
                const RegImage &ra = regs[a], &rb = regs[b];
                if (ra.dense.empty() || rb.dense.empty()) continue;
                const cv::Mat &ga = ra.dense, &gb = rb.dense;
                // coarse map a-gray -> b-gray (every 8 px), then interpolate
                const int S = 8;
                const int cw = ga.cols / S + 2, ch = ga.rows / S + 2;
                cv::Mat cmx(ch, cw, CV_32F), cmy(ch, cw, CV_32F);
                int valid = 0;
                for (int y = 0; y < ch; ++y)
                    for (int x = 0; x < cw; ++x) {
                        cv::Point2d ub;
                        bool ok = transfer(A, a, b, toFull({double(x * S), double(y * S)}, ra.denseScale),
                                           withMesh, ub);
                        cv::Point2d g = ok ? toGray(ub, rb.denseScale) : cv::Point2d(-1e4, -1e4);
                        cmx.at<float>(y, x) = (float)g.x;
                        cmy.at<float>(y, x) = (float)g.y;
                        if (ok && g.x >= 0 && g.y >= 0 && g.x < gb.cols && g.y < gb.rows) ++valid;
                    }
                if (valid < 16) continue;
                // the overlap: dense grid cells mapping inside b
                cv::Mat mx, my;
                cv::resize(cmx, mx, cv::Size(cw * S, ch * S), 0, 0, cv::INTER_LINEAR);
                cv::resize(cmy, my, cv::Size(cw * S, ch * S), 0, 0, cv::INTER_LINEAR);
                mx = mx(cv::Rect(0, 0, ga.cols, ga.rows));
                my = my(cv::Rect(0, 0, ga.cols, ga.rows));
                cv::Mat wb;
                cv::remap(gb, wb, mx, my, cv::INTER_LINEAR, cv::BORDER_CONSTANT, cv::Scalar(0));
                cv::Mat inb = (mx >= 2) & (my >= 2) & (mx <= gb.cols - 3) & (my <= gb.rows - 3);
                std::vector<cv::Point2d> pi, pj;
                for (int y0 = 0; y0 + B <= ga.rows; y0 += step)
                    for (int x0 = 0; x0 + B <= ga.cols; x0 += step) {
                        cv::Rect r(x0, y0, B, B);
                        if (cv::countNonZero(inb(r)) < B * B) continue;
                        cv::Mat pa = ga(r), pb = wb(r);
                        // 2D structure: both eigenvalues of the structure tensor
                        cv::Mat fa;
                        pa.convertTo(fa, CV_32F);
                        cv::Mat gx, gy;
                        cv::Sobel(fa, gx, CV_32F, 1, 0, 3);
                        cv::Sobel(fa, gy, CV_32F, 0, 1, 3);
                        double sxx = gx.dot(gx), syy = gy.dot(gy), sxy = gx.dot(gy);
                        double tr = sxx + syy, det = sxx * syy - sxy * sxy;
                        double disc = std::sqrt(std::max(0.0, tr * tr / 4 - det));
                        double l1 = tr / 2 + disc, l2 = tr / 2 - disc;
                        // mean squared gradient of the weaker direction (per pixel)
                        if (l2 / (B * B) < 400 || l2 < 0.08 * l1) continue;
                        cv::Mat fb;
                        pb.convertTo(fb, CV_32F);
                        cv::Point2d d;
                        double ratio = 0;
                        // the model is already good to a few pixels: prefer small shifts
                        if (!robustPhaseShift(fa, fb, win, withMesh ? B / 10.0 : B / 6.0, d, ratio)) continue;
                        if (ratio < 1.5 || std::hypot(d.x, d.y) > 0.3 * B) continue;
                        // content of block a at c is found in the warped b at c + d
                        cv::Point2d c(x0 + B / 2.0 - 0.5, y0 + B / 2.0 - 0.5), cb = c + d;
                        int ix = (int)cb.x, iy = (int)cb.y;
                        if (ix < 0 || iy < 0 || ix + 1 >= mx.cols || iy + 1 >= mx.rows) continue;
                        double fx = cb.x - ix, fy = cb.y - iy;
                        auto bil = [&](const cv::Mat& m) {
                            return (1 - fy) * ((1 - fx) * m.at<float>(iy, ix) + fx * m.at<float>(iy, ix + 1)) +
                                   fy * ((1 - fx) * m.at<float>(iy + 1, ix) + fx * m.at<float>(iy + 1, ix + 1));
                        };
                        cv::Point2d gbp(bil(mx), bil(my));
                        pi.push_back(toFull(c, ra.denseScale));
                        pj.push_back(toFull(gbp, rb.denseScale));
                    }
                if (pi.empty()) continue;
                pm.pi.insert(pm.pi.end(), pi.begin(), pi.end());
                pm.pj.insert(pm.pj.end(), pj.begin(), pj.end());
                pm.ba.resize(pm.pi.size() - pi.size(), 1);
                pm.ba.resize(pm.pi.size(), 0);
                total += (int)pi.size();
            }
        },
        resolveThreads(threads));
    return total;
}

}  // namespace stitchscan
