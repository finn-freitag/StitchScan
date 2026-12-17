// Output layout: straighten (document edges or dominant lines horizontal) and
// crop (detected document rectangle, otherwise largest well covered rectangle).
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <opencv2/imgcodecs.hpp>

#include "photometric.hpp"

namespace stitchscan {

namespace {

struct RectCand {
    cv::RotatedRect rr;
    double score = 0;
};

// Largest axis aligned rectangle of ones in a binary mask (histogram method).
cv::Rect maxRect(const cv::Mat& mask) {
    std::vector<int> h(mask.cols, 0);
    cv::Rect best;
    long bestA = 0;
    for (int y = 0; y < mask.rows; ++y) {
        const uchar* m = mask.ptr<uchar>(y);
        for (int x = 0; x < mask.cols; ++x) h[x] = m[x] ? h[x] + 1 : 0;
        std::vector<int> st;
        for (int x = 0; x <= mask.cols; ++x) {
            int cur = x < mask.cols ? h[x] : 0;
            while (!st.empty() && h[st.back()] >= cur) {
                int height = h[st.back()];
                st.pop_back();
                int left = st.empty() ? 0 : st.back() + 1;
                long a = long(height) * (x - left);
                if (a > bestA) {
                    bestA = a;
                    best = cv::Rect(left, y - height + 1, x - left, height);
                }
            }
            st.push_back(x);
        }
    }
    return best;
}

double dominantAngle(const cv::Mat& gray, const cv::Mat& mask, double& confidence) {
    cv::Mat edges;
    cv::Canny(gray, edges, 40, 120);
    edges.setTo(0, ~mask);
    std::vector<cv::Vec4i> lines;
    int minLen = std::max(20, std::min(gray.cols, gray.rows) / 25);
    cv::HoughLinesP(edges, lines, 1, CV_PI / 720, 40, minLen, 3);
    const int B = 180;  // 0.5 degree bins over [-45, 45)
    std::vector<double> hist(B, 0);
    double total = 0;
    for (auto& l : lines) {
        double dx = l[2] - l[0], dy = l[3] - l[1];
        double len = std::hypot(dx, dy);
        double a = std::atan2(dy, dx) * 180 / CV_PI;
        while (a >= 45) a -= 90;
        while (a < -45) a += 90;
        int b = std::clamp(int((a + 45) * 2), 0, B - 1);
        hist[b] += len;
        total += len;
    }
    if (total <= 0) {
        confidence = 0;
        return 0;
    }
    int best = 0;
    double bestV = -1;
    for (int b = 0; b < B; ++b) {
        double v = hist[(b + B - 1) % B] + hist[b] + hist[(b + 1) % B];
        if (v > bestV) {
            bestV = v;
            best = b;
        }
    }
    // weighted mean around the peak
    double s = 0, ws = 0;
    for (int d = -2; d <= 2; ++d) {
        int b = (best + d + B) % B;
        double a = (best + d) * 0.5 - 45 + 0.25;
        s += hist[b] * a;
        ws += hist[b];
    }
    confidence = bestV / total;
    return ws > 0 ? s / ws : 0;
}

// Robust rectangle fit to the outline of a (paper) blob. Unlike minAreaRect
// it ignores protrusions (a neighbouring sheet, a folded label, a bright patch
// of the surface merging with the paper) and outline parts that only follow
// the border of the photographed area: for every candidate rotation the
// outline is histogrammed along x and y; straight edges are sharp peaks. The
// rotation with the strongest edges wins, every side sits on its strongest
// edge in the outer part of the blob.
struct RectFit {
    double theta = 0;     // radians, rotation of the rectangle axes
    cv::Point2d m;        // reference point (preview px)
    double pos[4] = {0, 0, 0, 0};  // left, right, top, bottom in rotated coords around m
    double sup[4] = {0, 0, 0, 0};  // edge support as fraction of the side length

    cv::Point2d toPreview(double u, double v) const {
        double c = std::cos(theta), s = std::sin(theta);
        return {m.x + c * u - s * v, m.y + s * u + c * v};
    }
    cv::RotatedRect rotated() const {
        cv::Point2d cp = toPreview((pos[0] + pos[1]) / 2, (pos[2] + pos[3]) / 2);
        return cv::RotatedRect(cv::Point2f((float)cp.x, (float)cp.y),
                               cv::Size2f((float)(pos[1] - pos[0]), (float)(pos[3] - pos[2])),
                               (float)(theta * 180 / CV_PI));
    }
};

bool fitRectRobust(const std::vector<cv::Point>& c, const cv::Mat& covMask, RectFit& F) {
    // outline points next to the coverage border say nothing about the paper
    cv::Mat inner;
    cv::erode(covMask, inner, cv::getStructuringElement(cv::MORPH_RECT, {9, 9}));
    std::vector<cv::Point2d> pts;
    pts.reserve(c.size());
    cv::Point2d m(0, 0);
    for (auto& p : c) m += cv::Point2d(p.x, p.y);
    if (c.empty()) return false;
    m /= (double)c.size();
    for (auto& p : c)
        if (inner.at<uchar>(p)) pts.push_back(cv::Point2d(p.x - m.x, p.y - m.y));
    const int n = (int)pts.size();
    if (n < 40) return false;
    // overall extent from the full outline (incl. border parts)
    std::vector<double> hx, hy;
    struct Sides {
        double pos[4] = {-1, -1, -1, -1}, sup[4] = {0, 0, 0, 0}, score = -1;
    };
    auto evalAngle = [&](double theta, Sides& S) {
        const double ct = std::cos(theta), st = std::sin(theta);
        double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
        for (auto& p0 : c) {
            double dx = p0.x - m.x, dy = p0.y - m.y;
            double u = ct * dx + st * dy, v = -st * dx + ct * dy;
            x0 = std::min(x0, u);
            x1 = std::max(x1, u);
            y0 = std::min(y0, v);
            y1 = std::max(y1, v);
        }
        int W = (int)std::ceil(x1 - x0) + 2, H = (int)std::ceil(y1 - y0) + 2;
        hx.assign(W, 0);
        hy.assign(H, 0);
        for (auto& p : pts) {
            double u = ct * p.x + st * p.y, v = -st * p.x + ct * p.y;
            hx[std::clamp((int)std::lround(u - x0), 0, W - 1)] += 1;
            hy[std::clamp((int)std::lround(v - y0), 0, H - 1)] += 1;
        }
        // tolerance: stitched paper edges are straight only to a few pixels
        const int hw = std::max(1, (int)std::lround(0.003 * std::max(W, H)));
        auto peak = [hw](const std::vector<double>& h, int from, int to, double& sup) {
            int mm = (int)h.size(), bi = -1;
            double bv = 0;
            for (int i = std::max(0, from); i <= std::min(mm - 1, to); ++i) {
                double v = 0;
                for (int d = -hw; d <= hw; ++d)
                    if (i + d >= 0 && i + d < mm) v += h[i + d];
                if (v > bv) {
                    bv = v;
                    bi = i;
                }
            }
            sup = bv;
            if (bi < 0) return -1.0;
            double s = 0, w = 0;
            for (int d = -hw; d <= hw; ++d)
                if (bi + d >= 0 && bi + d < mm) {
                    s += h[bi + d] * (bi + d);
                    w += h[bi + d];
                }
            return w > 0 ? s / w : (double)bi;
        };
        S.pos[0] = peak(hx, 0, int(0.35 * W), S.sup[0]);
        S.pos[1] = peak(hx, int(0.65 * W), W - 1, S.sup[1]);
        S.pos[2] = peak(hy, 0, int(0.35 * H), S.sup[2]);
        S.pos[3] = peak(hy, int(0.65 * H), H - 1, S.sup[3]);
        // sides without edge evidence fall back to the extent
        if (S.pos[0] < 0) S.pos[0] = 0;
        if (S.pos[1] < 0) S.pos[1] = W - 1;
        if (S.pos[2] < 0) S.pos[2] = 0;
        if (S.pos[3] < 0) S.pos[3] = H - 1;
        S.pos[0] += x0;
        S.pos[1] += x0;
        S.pos[2] += y0;
        S.pos[3] += y0;
        S.score = S.sup[0] + S.sup[1] + S.sup[2] + S.sup[3];
    };
    Sides best;
    double bestT = 0;
    for (double a = -45; a < 45; a += 0.5) {
        Sides S;
        evalAngle(a * CV_PI / 180, S);
        if (S.score > best.score) {
            best = S;
            bestT = a;
        }
    }
    for (double a = bestT - 0.5; a <= bestT + 0.5; a += 0.05) {
        Sides S;
        evalAngle(a * CV_PI / 180, S);
        if (S.score > best.score) {
            best = S;
            bestT = a;
        }
    }
    F.theta = bestT * CV_PI / 180;
    F.m = m;
    double w = best.pos[1] - best.pos[0], h = best.pos[3] - best.pos[2];
    if (w < 20 || h < 20) return false;
    for (int k = 0; k < 4; ++k) {
        F.pos[k] = best.pos[k];
        F.sup[k] = best.sup[k] / (k < 2 ? h : w);
    }
    if (debugEnabled())
        fprintf(stderr, "robust fit theta=%.2f deg support l=%.2f r=%.2f t=%.2f b=%.2f\n", bestT,
                F.sup[0], F.sup[1], F.sup[2], F.sup[3]);
    return true;
}

// Moves every side of the fit to the strongest consistent brightness step
// (paper brighter inside) along the whole side, measured on the preview.
// This finds paper edges that the binarization missed, e.g. a sheet lying on
// another light sheet. Returns the per side mean step (gray levels).
void refineSides(const cv::Mat& gray, const cv::Mat& covMask, RectFit& F, double step[4]) {
    const double w = F.pos[1] - F.pos[0], h = F.pos[3] - F.pos[2];
    const double padX = 0.2 * w, padY = 0.2 * h;
    const double u0 = F.pos[0] - padX, v0 = F.pos[2] - padY;
    const int RW = (int)std::ceil(w + 2 * padX), RH = (int)std::ceil(h + 2 * padY);
    // rotated image: dst (x, y) <- preview point toPreview(u0 + x, v0 + y)
    const double c = std::cos(F.theta), s = std::sin(F.theta);
    cv::Mat M = (cv::Mat_<double>(2, 3) << c, -s, F.m.x + c * u0 - s * v0, s, c,
                 F.m.y + s * u0 + c * v0);
    cv::Mat G, V;
    cv::warpAffine(gray, G, M, cv::Size(RW, RH), cv::INTER_LINEAR | cv::WARP_INVERSE_MAP);
    cv::warpAffine(covMask, V, M, cv::Size(RW, RH), cv::INTER_NEAREST | cv::WARP_INVERSE_MAP,
                   cv::BORDER_CONSTANT, cv::Scalar(0));
    static int dbgNo = 0;
    if (debugEnabled()) cv::imwrite("/tmp/ss_rot" + std::to_string(dbgNo++) + ".png", G);
    G.convertTo(G, CV_32F);
    const int dim = std::max(RW, RH);
    const int gap = std::max(2, (int)std::lround(0.002 * dim));
    const int win = std::max(4, (int)std::lround(0.008 * dim));
    for (int side = 0; side < 4; ++side) {
        const bool vert = side < 2;  // left/right edges are vertical lines
        cv::Mat g = vert ? G : G.t(), v = vert ? V : V.t();
        // along: rows of g span the side's length (inner 90%)
        double a0 = vert ? F.pos[2] - v0 : F.pos[0] - u0, a1 = vert ? F.pos[3] - v0 : F.pos[1] - u0;
        double len = a1 - a0;
        int r0 = std::max(0, (int)(a0 + 0.05 * len)), r1 = std::min(g.rows - 1, (int)(a1 - 0.05 * len));
        double cur = (vert ? F.pos[side] - u0 : F.pos[side] - v0);
        double span = vert ? w : h;
        // a side with a clean straight outline only snaps to the exact edge;
        // weak sides search widely (mostly inwards, the blob ran over the edge)
        const bool strong = F.sup[side] >= 0.5;
        const double inw = strong ? 0.01 : 0.35, outw = strong ? 0.01 : 0.1;
        // inside is to the right of a left/top edge, to the left of a right/bottom edge
        const bool lowSide = side == 0 || side == 2;
        const double sign = lowSide ? 1 : -1;
        int x0 = (int)(cur - (lowSide ? outw : inw) * span) - 2;
        int x1 = (int)std::ceil(cur + (lowSide ? inw : outw) * span) + 2;
        x0 = std::max(x0, gap + win);
        x1 = std::min(x1, g.cols - 1 - gap - win);
        std::vector<double> score(g.cols, 0);
        std::vector<double> cs(g.cols + 1), cv_(g.cols + 1);
        for (int r = r0; r <= r1; ++r) {
            const float* gp = g.ptr<float>(r);
            const uchar* vp = v.ptr<uchar>(r);
            cs[0] = cv_[0] = 0;
            for (int x = 0; x < g.cols; ++x) {
                cs[x + 1] = cs[x] + gp[x];
                cv_[x + 1] = cv_[x] + (vp[x] ? 1 : 0);
            }
            for (int x = x0; x <= x1; ++x) {
                int ra0 = x + gap, ra1 = x + gap + win;      // [ra0, ra1)
                int la0 = x - gap - win + 1, la1 = x - gap + 1;
                if (cv_[ra1] - cv_[ra0] < win || cv_[la1] - cv_[la0] < win) continue;
                double right = (cs[ra1] - cs[ra0]) / win, left = (cs[la1] - cs[la0]) / win;
                double st = sign * (right - left);
                score[x] += std::clamp(st, -60.0, 60.0);
            }
        }
        const double rows = std::max(1, r1 - r0 + 1);
        int bx = -1;
        double bv = 0;
        for (int x = x0; x <= x1; ++x)
            if (score[x] / rows > bv) {
                bv = score[x] / rows;
                bx = x;
            }
        // the window score is flat over the edge ramp: snap to the steepest
        // point of the averaged profile so the edge is not biased inwards
        if (bx >= 0) {
            int p0 = std::max(1, bx - gap - win), p1 = std::min(g.cols - 2, bx + gap + win);
            std::vector<double> P(g.cols, 0), N(g.cols, 0);
            for (int r = r0; r <= r1; ++r) {
                const float* gp = g.ptr<float>(r);
                const uchar* vp = v.ptr<uchar>(r);
                for (int x = p0 - 1; x <= p1 + 1; ++x)
                    if (vp[x]) {
                        P[x] += gp[x];
                        N[x] += 1;
                    }
            }
            double bd = 0;
            int sx = bx;
            for (int x = p0; x <= p1; ++x) {
                if (N[x - 1] <= 0 || N[x + 1] <= 0) continue;
                double d = sign * (P[x + 1] / N[x + 1] - P[x - 1] / N[x - 1]);
                if (d > bd) {
                    bd = d;
                    sx = x;
                }
            }
            bx = sx;
        }
        step[side] = bv;
        if (debugEnabled())
            fprintf(stderr, "refine side %d: %.1f -> %d (step %.1f)\n", side, cur, bx, bv);
        if (bx >= 0 && bv >= 6) F.pos[side] = bx + (vert ? u0 : v0);
    }
}

}  // namespace

void solveLayout(Alignment& A, const cv::Mat& preview8, const cv::Mat& cov,
                 const cv::Point2d& previewOrigin, double previewPPU, const AnalyzeOptions& opt) {
    Layout& L = A.layout;
    cv::Mat mask = cov > 0;
    // shrink coverage a little: borders of the mosaic are unreliable
    cv::erode(mask, mask, cv::getStructuringElement(cv::MORPH_RECT, {3, 3}));
    cv::Mat gray;
    cv::cvtColor(preview8, gray, cv::COLOR_BGR2GRAY);
    const double covArea = cv::countNonZero(mask);
    const int minDim = std::min(gray.cols, gray.rows);
    if (debugEnabled()) {
        cv::imwrite("/tmp/ss_pv.jpg", preview8);
        cv::imwrite("/tmp/ss_mask.png", mask);
    }

    // ---- document rectangle candidates
    RectCand best;
    if (opt.autoCrop && covArea > 0) {
        std::vector<cv::Mat> bins;
        // (a) Otsu on brightness: paper vs darker background
        {
            cv::Mat g = gray.clone();
            g.setTo(0, ~mask);
            cv::Mat b;
            std::vector<uchar> v;
            for (int y = 0; y < g.rows; ++y)
                for (int x = 0; x < g.cols; ++x)
                    if (mask.at<uchar>(y, x)) v.push_back(g.at<uchar>(y, x));
            cv::Mat vm(v, false);
            double t = cv::threshold(vm, vm.clone(), 0, 255, cv::THRESH_BINARY | cv::THRESH_OTSU);
            cv::threshold(g, b, t, 255, cv::THRESH_BINARY);
            bins.push_back(b);
        }
        // (b) edges, closed into regions
        {
            cv::Mat e;
            cv::Mat bl;
            cv::GaussianBlur(gray, bl, cv::Size(0, 0), 1.5);
            cv::Canny(bl, e, 30, 90);
            cv::dilate(e, e, cv::getStructuringElement(cv::MORPH_RECT, {3, 3}));
            cv::Mat filled = cv::Mat::zeros(e.size(), CV_8U);
            std::vector<std::vector<cv::Point>> cs;
            cv::findContours(e, cs, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
            for (size_t k = 0; k < cs.size(); ++k)
                cv::drawContours(filled, cs, (int)k, 255, cv::FILLED);
            bins.push_back(filled);
        }
        for (auto& b : bins) {
            int k = std::max(3, minDim / 60) | 1;
            cv::Mat se = cv::getStructuringElement(cv::MORPH_ELLIPSE, {k, k});
            cv::morphologyEx(b, b, cv::MORPH_CLOSE, se);
            cv::morphologyEx(b, b, cv::MORPH_OPEN, se);
            b &= mask;
            std::vector<std::vector<cv::Point>> cs;
            cv::findContours(b, cs, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_NONE);
            static int binNo = 0;
            if (debugEnabled()) cv::imwrite("/tmp/ss_bin" + std::to_string(binNo++) + ".png", b);
            for (auto& c : cs) {
                double area = cv::contourArea(c);
                if (debugEnabled() && area > 0.05 * covArea) {
                    cv::RotatedRect r0 = cv::minAreaRect(c);
                    fprintf(stderr, "cand area=%.3f rect=%.3f ang=%.1f\n", area / covArea,
                            area / std::max(1.0, (double)r0.size.area()), r0.angle);
                }
                if (area < 0.12 * covArea) continue;
                cv::RotatedRect rr = cv::minAreaRect(c);
                double ra = rr.size.area();
                if (ra <= 0) continue;
                double rect = area / ra;
                {
                    // Fit the paper's straight edges (robust against parts that
                    // overlap or stick out). Only if that fails, a clean blob
                    // may use its enclosing rectangle.
                    auto robust = [&]() -> bool {
                        RectFit fit;
                        if (!fitRectRobust(c, mask, fit)) return false;
                        double step[4];
                        refineSides(gray, mask, fit, step);
                        // every side needs evidence: a straight outline or a clear step
                        double supSum = 0;
                        for (int k = 0; k < 4; ++k) {
                            if (fit.sup[k] < 0.25 && step[k] < 10) return false;
                            supSum += std::min(1.0, std::max(fit.sup[k], step[k] / 20));
                        }
                        if (supSum < 2.4) return false;
                        cv::RotatedRect fr = fit.rotated();
                        cv::Mat fm = cv::Mat::zeros(mask.size(), CV_8U), blob = cv::Mat::zeros(mask.size(), CV_8U);
                        cv::Point2f fp[4];
                        fr.points(fp);
                        std::vector<cv::Point> fpoly(fp, fp + 4);
                        cv::fillConvexPoly(fm, fpoly, 255);
                        std::vector<std::vector<cv::Point>> one{c};
                        cv::drawContours(blob, one, 0, 255, cv::FILLED);
                        double inter = cv::countNonZero(fm & blob);
                        double fill = inter / std::max(1.0, (double)cv::countNonZero(fm));
                        double share = inter / std::max(1.0, area);
                        if (debugEnabled())
                            fprintf(stderr, "robust rect fill=%.3f share=%.3f\n", fill, share);
                        if (fill < 0.85 || share < 0.6) return false;
                        if (debugEnabled()) {
                            cv::Mat dbg = preview8.clone();
                            cv::polylines(dbg, fpoly, true, cv::Scalar(0, 0, 255), 3);
                            cv::imwrite("/tmp/ss_fit.jpg", dbg);
                        }
                        rr = fr;
                        area = inter;
                        rect = fill;
                        return true;
                    };
                    if (!robust() && rect < 0.9) continue;
                }
                // the rectangle must be inside the covered area
                cv::Mat rm = cv::Mat::zeros(mask.size(), CV_8U);
                cv::Point2f pts[4];
                rr.points(pts);
                std::vector<cv::Point> poly(pts, pts + 4);
                cv::fillConvexPoly(rm, poly, 255);
                double inside = cv::countNonZero(rm & mask) / std::max(1.0, (double)cv::countNonZero(rm));
                if (debugEnabled()) fprintf(stderr, "inside=%.3f\n", inside);
                if (inside < 0.97) continue;
                // reject when the "document" is just the coverage itself (no
                // document border visible): its border must have contrast
                cv::Mat ring;
                cv::Mat inner = cv::Mat::zeros(mask.size(), CV_8U);
                cv::RotatedRect shrunk(rr.center, rr.size * 0.97f, rr.angle);
                shrunk.points(pts);
                std::vector<cv::Point> poly2(pts, pts + 4);
                cv::fillConvexPoly(inner, poly2, 255);
                cv::Mat outer = cv::Mat::zeros(mask.size(), CV_8U);
                cv::RotatedRect grown(rr.center, rr.size * 1.04f, rr.angle);
                grown.points(pts);
                std::vector<cv::Point> poly3(pts, pts + 4);
                cv::fillConvexPoly(outer, poly3, 255);
                cv::Mat outside = outer & ~rm & mask;
                cv::Mat inRing = rm & ~inner;
                if (cv::countNonZero(outside) < 0.15 * cv::countNonZero(outer & ~rm)) continue;
                double mIn = cv::mean(gray, inRing)[0], mOut = cv::mean(gray, outside)[0];
                if (debugEnabled()) fprintf(stderr, "ring out=%d/%d mIn=%.1f mOut=%.1f\n", cv::countNonZero(outside), cv::countNonZero(outer & ~rm), mIn, mOut);
                if (std::abs(mIn - mOut) < 12) continue;
                // A document is lighter than the surface it lies on. A darker
                // rectangle on bright surroundings is a frame/map/photo *inside*
                // the document (typically when the sheet's border was not fully
                // photographed) and must not become the crop.
                if (mOut > mIn) continue;
                double score = area * rect;
                if (score > best.score) {
                    best.rr = rr;
                    best.score = score;
                }
            }
        }
    }

    double theta = 0;  // rotation of the output frame relative to the plane
    bool doc = best.score > 0;
    if (doc) {
        // minAreaRect angle convention varies; derive from the box edges
        cv::Point2f p[4];
        best.rr.points(p);
        double bestAng = 0, bestLen = 0;
        for (int k = 0; k < 4; ++k) {
            cv::Point2f d = p[(k + 1) % 4] - p[k];
            double len = std::hypot(d.x, d.y);
            double a = std::atan2(d.y, d.x);
            // fold into [-45, 45) degrees
            while (a >= CV_PI / 4) a -= CV_PI / 2;
            while (a < -CV_PI / 4) a += CV_PI / 2;
            if (len > bestLen) {
                bestLen = len;
                bestAng = a;
            }
        }
        theta = bestAng;
    } else if (opt.autoStraighten) {
        double conf;
        double a = dominantAngle(gray, mask, conf);
        if (conf > 0.2) theta = a * CV_PI / 180;
    }

    // rotate the preview by theta and find crop in rotated coordinates
    auto toRot = [&](const cv::Point2d& p) {  // preview px -> rotated frame (px units)
        double c = std::cos(theta), s = std::sin(theta);
        return cv::Point2d(c * p.x + s * p.y, -s * p.x + c * p.y);
    };
    // bounding box of coverage in rotated frame
    std::vector<cv::Point> nz;
    cv::findNonZero(mask, nz);
    if (nz.empty()) return;
    double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
    for (auto& q : nz) {
        cv::Point2d r = toRot(cv::Point2d(q.x, q.y));
        x0 = std::min(x0, r.x);
        y0 = std::min(y0, r.y);
        x1 = std::max(x1, r.x);
        y1 = std::max(y1, r.y);
    }
    // rotated mask
    cv::Mat rmask((int)std::ceil(y1 - y0) + 1, (int)std::ceil(x1 - x0) + 1, CV_8U, cv::Scalar(0));
    {
        double c = std::cos(theta), s = std::sin(theta);
        // rotated(x,y) = R(-theta) p - (x0,y0)  =>  p = R(theta) (r + (x0,y0))
        cv::Mat M = (cv::Mat_<double>(2, 3) << c, -s, c * x0 - s * y0, s, c, s * x0 + c * y0);
        cv::warpAffine(mask, rmask, M, rmask.size(), cv::INTER_NEAREST | cv::WARP_INVERSE_MAP);
    }

    auto setFrame = [&](double rx, double ry, double w, double h, cv::Point2d& origin,
                        double& W, double& H) {
        // rotated px (rx,ry) relative to (x0,y0) -> preview px -> plane
        double c = std::cos(theta), s = std::sin(theta);
        double ax = rx + x0, ay = ry + y0;
        cv::Point2d p(c * ax - s * ay, s * ax + c * ay);
        origin = previewOrigin + p / previewPPU;
        W = w / previewPPU;
        H = h / previewPPU;
    };
    setFrame(0, 0, rmask.cols, rmask.rows, L.fullOrigin, L.fullWidth, L.fullHeight);
    L.theta = theta;

    if (doc) {
        cv::Point2f p[4];
        best.rr.points(p);
        double rx0 = 1e300, ry0 = 1e300, rx1 = -1e300, ry1 = -1e300;
        for (auto& q : p) {
            cv::Point2d r = toRot(cv::Point2d(q.x, q.y));
            rx0 = std::min(rx0, r.x);
            ry0 = std::min(ry0, r.y);
            rx1 = std::max(rx1, r.x);
            ry1 = std::max(ry1, r.y);
        }
        // keep a small margin around the sheet: a sliver of background is
        // better than cutting off content at a slightly wavy edge. The
        // margin is limited to the photographed area.
        double gap = 0.008 * std::max(rx1 - rx0, ry1 - ry0) + 2.0;
        double cx0 = std::max(0.0, rx0 - x0 - gap), cy0 = std::max(0.0, ry0 - y0 - gap);
        double cx1 = std::min((double)rmask.cols, rx1 - x0 + gap);
        double cy1 = std::min((double)rmask.rows, ry1 - y0 + gap);
        setFrame(cx0, cy0, cx1 - cx0, cy1 - cy0, L.origin, L.width, L.height);
        L.documentFound = true;
    } else {
        cv::Rect r = maxRect(rmask);
        double area = cv::countNonZero(rmask);
        if (opt.autoCrop && r.area() >= 0.8 * area) {
            setFrame(r.x + 1, r.y + 1, r.width - 2, r.height - 2, L.origin, L.width, L.height);
        } else {
            L.origin = L.fullOrigin;
            L.width = L.fullWidth;
            L.height = L.fullHeight;
        }
        L.documentFound = false;
    }
}

}  // namespace stitchscan
