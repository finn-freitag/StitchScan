#include "registration.hpp"

#include <opencv2/calib3d.hpp>
#include <opencv2/flann.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <set>

namespace stitchscan {

static void rootSift(cv::Mat& d) {
    for (int r = 0; r < d.rows; ++r) {
        float* p = d.ptr<float>(r);
        double s = 0;
        for (int c = 0; c < d.cols; ++c) s += std::abs(p[c]);
        if (s <= 0) continue;
        for (int c = 0; c < d.cols; ++c) p[c] = (float)std::sqrt(std::abs(p[c]) / s);
    }
}

bool loadRegImage(const InputImage& in, const AnalyzeOptions& opt, RegImage& out,
                  std::string& err) {
    cv::Mat img = cv::imread(in.path, cv::IMREAD_COLOR);
    if (img.empty()) {
        err = "cannot read image " + in.path;
        return false;
    }
    out.width = img.cols;
    out.height = img.rows;
    int maxDim = std::max(img.cols, img.rows);

    // registration image
    cv::Mat gray;
    cv::cvtColor(img, gray, cv::COLOR_BGR2GRAY);
    cv::Mat reg = gray;
    out.regScale = 1;
    if (maxDim > opt.registrationMaxDim) {
        double s = double(opt.registrationMaxDim) / maxDim;
        cv::resize(gray, reg, cv::Size(), s, s, cv::INTER_AREA);
        out.regScale = double(img.cols) / reg.cols;
    }

    // gray copy for dense matching in overlaps (local deghosting)
    {
        const int ddim = 1600;
        if (std::max(reg.cols, reg.rows) > ddim) {
            double s = double(ddim) / std::max(reg.cols, reg.rows);
            cv::resize(reg, out.dense, cv::Size(), s, s, cv::INTER_AREA);
        } else {
            out.dense = reg.clone();
        }
        out.denseScale = double(img.cols) / out.dense.cols;
    }

    // sharpness (variance of Laplacian at registration scale)
    {
        cv::Mat lap;
        cv::Laplacian(reg, lap, CV_32F, 3);
        cv::Scalar mean, sd;
        cv::meanStdDev(lap, mean, sd);
        out.sharpness = sd[0] * sd[0];
    }

    // features: SIFT with a low contrast threshold (faint pencil, pale maps).
    // Coarse features (~1200 px) are robust against repetitive content such as
    // text; fine features give the precision.
    auto detect = [&](const cv::Mat& g, double scale, int maxF, std::vector<cv::Point2f>& pts,
                      cv::Mat& desc) {
        auto sift = cv::SIFT::create(maxF, 3, 0.015, 10, 1.6);
        std::vector<cv::KeyPoint> kps;
        sift->detectAndCompute(g, cv::noArray(), kps, desc);
        if (!desc.empty()) rootSift(desc);
        pts.resize(kps.size());
        for (size_t k = 0; k < kps.size(); ++k)
            pts[k] = cv::Point2f(float((kps[k].pt.x + 0.5) * scale - 0.5),
                                 float((kps[k].pt.y + 0.5) * scale - 0.5));
    };
    detect(reg, out.regScale, opt.maxFeatures, out.pts, out.desc);
    {
        int cdim = std::min(1200, opt.registrationMaxDim);
        cv::Mat c = reg;
        double cs = out.regScale;
        if (std::max(reg.cols, reg.rows) > cdim) {
            double s = double(cdim) / std::max(reg.cols, reg.rows);
            cv::resize(reg, c, cv::Size(), s, s, cv::INTER_AREA);
            cs = double(img.cols) / c.cols;
        }
        detect(c, cs, 5000, out.cpts, out.cdesc);
        out.coarseScale = cs;
    }

    // small linear color copy for photometric analysis and previews
    double ss = std::min(1.0, 640.0 / maxDim);
    cv::Mat small8;
    cv::resize(img, small8, cv::Size(), ss, ss, cv::INTER_AREA);
    out.smallScale = double(img.cols) / small8.cols;
    static float lut[256];
    static bool lutInit = false;
    if (!lutInit) {
        for (int v = 0; v < 256; ++v) lut[v] = (float)srgbToLinear(v / 255.0);
        lutInit = true;
    }
    out.small.create(small8.size(), CV_32FC3);
    for (int y = 0; y < small8.rows; ++y) {
        const uchar* s = small8.ptr<uchar>(y);
        float* d = out.small.ptr<float>(y);
        for (int x = 0; x < small8.cols * 3; ++x) d[x] = lut[s[x]];
    }
    out.ok = true;
    return true;
}

namespace {

struct Index {
    std::unique_ptr<cv::flann::Index> idx;
};

int ratioMatches(const cv::Mat& qd, cv::flann::Index& index, float ratio,
                 std::vector<std::pair<int, int>>* out) {
    if (qd.empty()) return 0;
    cv::Mat ind, dist;
    index.knnSearch(qd, ind, dist, 2, cv::flann::SearchParams(48));
    int n = 0;
    for (int r = 0; r < qd.rows; ++r) {
        float d0 = dist.at<float>(r, 0), d1 = dist.at<float>(r, 1);
        // distances are squared L2
        if (d0 < ratio * ratio * d1) {
            ++n;
            if (out) out->push_back({r, ind.at<int>(r, 0)});
        }
    }
    return n;
}

bool sanePolygon(const cv::Matx33d& H, int w, int h, int w2, int h2) {
    std::vector<cv::Point2d> c = {{0, 0}, {double(w), 0}, {double(w), double(h)}, {0, double(h)}};
    std::vector<cv::Point2f> m;
    for (auto& p : c) {
        cv::Vec3d q = H * cv::Vec3d(p.x, p.y, 1);
        if (q[2] <= 1e-9) return false;
        m.emplace_back(float(q[0] / q[2]), float(q[1] / q[2]));
    }
    if (!cv::isContourConvex(m)) return false;
    double a = std::abs(cv::contourArea(m));
    double ratio = a / (double(w2) * h2);
    double ar = double(w) * h / (double(w2) * h2);
    return ratio > 0.2 * ar && ratio < 5 * ar;
}

}  // namespace

// Guided matching of fine features: for every fine keypoint of image i, only
// fine keypoints of image j near its predicted position (via H) compete.
template <typename Pred>
static void guidedMatch(const RegImage& a, const RegImage& b, const Pred& predict, double radius,
                        std::vector<cv::Point2f>& pa, std::vector<cv::Point2f>& pb) {
    if (a.desc.empty() || b.desc.empty()) return;
    const double cell = radius;
    const int gw = int(b.width / cell) + 1, gh = int(b.height / cell) + 1;
    std::vector<std::vector<int>> grid(gw * gh);
    for (int k = 0; k < (int)b.pts.size(); ++k) {
        int cx = std::clamp(int(b.pts[k].x / cell), 0, gw - 1);
        int cy = std::clamp(int(b.pts[k].y / cell), 0, gh - 1);
        grid[cy * gw + cx].push_back(k);
    }
    std::vector<int> bestFor(b.pts.size(), -1);
    std::vector<float> bestD(b.pts.size(), 1e30f);
    std::vector<std::pair<int, int>> cand;
    for (int k = 0; k < (int)a.pts.size(); ++k) {
        double px, py;
        if (!predict(a.pts[k], px, py)) continue;
        if (px < -radius || py < -radius || px > b.width + radius || py > b.height + radius) continue;
        int cx = int(px / cell), cy = int(py / cell);
        float d1 = 1e30f, d2 = 1e30f;
        int best = -1;
        const float* da = a.desc.ptr<float>(k);
        for (int yy = cy - 1; yy <= cy + 1; ++yy)
            for (int xx = cx - 1; xx <= cx + 1; ++xx) {
                if (xx < 0 || yy < 0 || xx >= gw || yy >= gh) continue;
                for (int m : grid[yy * gw + xx]) {
                    double dx = b.pts[m].x - px, dy = b.pts[m].y - py;
                    if (dx * dx + dy * dy > radius * radius) continue;
                    const float* db = b.desc.ptr<float>(m);
                    float d = 0;
                    for (int c = 0; c < b.desc.cols; ++c) {
                        float t = da[c] - db[c];
                        d += t * t;
                    }
                    if (d < d1) {
                        d2 = d1;
                        d1 = d;
                        best = m;
                    } else if (d < d2) {
                        d2 = d;
                    }
                }
            }
        if (best < 0 || d1 > 0.36f) continue;  // squared RootSIFT distance
        if (d2 < 1e29f && d1 > 0.8f * 0.8f * d2) continue;
        if (d1 < bestD[best]) {
            bestD[best] = d1;
            bestFor[best] = k;
        }
    }
    for (int m = 0; m < (int)b.pts.size(); ++m)
        if (bestFor[m] >= 0) {
            pa.push_back(a.pts[bestFor[m]]);
            pb.push_back(b.pts[m]);
        }
}

// Matches between photos of non-flat paper deviate from a homography by a
// smoothly varying parallax. A match is accepted when its deviation agrees
// with the deviation of its neighbors (local consistency).
struct ResidualField {
    int gw = 12, gh = 9;
    double w = 1, h = 1;
    std::vector<cv::Point2f> cell;
    cv::Point2f at(const cv::Point2f& p) const {
        double gx = std::clamp(p.x / w * gw - 0.5, 0.0, gw - 1.0);
        double gy = std::clamp(p.y / h * gh - 0.5, 0.0, gh - 1.0);
        int x0 = std::min((int)gx, gw - 2), y0 = std::min((int)gy, gh - 2);
        float fx = float(gx - x0), fy = float(gy - y0);
        auto c = [&](int y, int x) { return cell[y * gw + x]; };
        return (c(y0, x0) * (1 - fx) + c(y0, x0 + 1) * fx) * (1 - fy) +
               (c(y0 + 1, x0) * (1 - fx) + c(y0 + 1, x0 + 1) * fx) * fy;
    }
};

static float median(std::vector<float>& v) {
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
}

// Returns accepted mask; fills residual field (H(p) - q, smoothed).
static std::vector<char> localConsistency(const std::vector<cv::Point2f>& pa,
                                          const std::vector<cv::Point2f>& pb,
                                          const cv::Matx33d& H, int w, int h, double maxRes,
                                          double tol, ResidualField& field,
                                          const cv::Mat* fallback = nullptr) {
    const size_t n = pa.size();
    std::vector<cv::Point2f> r(n);
    std::vector<char> ok(n, 0);
    for (size_t k = 0; k < n; ++k) {
        cv::Vec3d q = H * cv::Vec3d(pa[k].x, pa[k].y, 1);
        r[k] = cv::Point2f(float(q[0] / q[2] - pb[k].x), float(q[1] / q[2] - pb[k].y));
        ok[k] = std::hypot(r[k].x, r[k].y) < maxRes;
    }
    field.w = w;
    field.h = h;
    const double R = 0.07 * std::hypot(w, h);
    for (int pass = 0; pass < 2; ++pass) {
        // neighbor medians on a coarse grid of buckets
        const int B = 16;
        std::vector<std::vector<int>> buckets(B * B);
        for (size_t k = 0; k < n; ++k)
            if (ok[k]) {
                int bx = std::clamp(int(pa[k].x / w * B), 0, B - 1);
                int by = std::clamp(int(pa[k].y / h * B), 0, B - 1);
                buckets[by * B + bx].push_back((int)k);
            }
        int rb = int(std::ceil(R / (double(w) / B))) + 1;
        std::vector<char> next(n, 0);
        for (size_t k = 0; k < n; ++k) {
            if (!ok[k] && pass == 1) continue;
            int bx = std::clamp(int(pa[k].x / w * B), 0, B - 1);
            int by = std::clamp(int(pa[k].y / h * B), 0, B - 1);
            std::vector<float> xs, ys;
            for (int yy = std::max(0, by - rb); yy <= std::min(B - 1, by + rb); ++yy)
                for (int xx = std::max(0, bx - rb); xx <= std::min(B - 1, bx + rb); ++xx)
                    for (int m : buckets[yy * B + xx]) {
                        if ((size_t)m == k) continue;
                        if (std::hypot(pa[m].x - pa[k].x, pa[m].y - pa[k].y) > R) continue;
                        xs.push_back(r[m].x);
                        ys.push_back(r[m].y);
                    }
            if (xs.size() < 4) {
                // too sparse for a local check: trust the global robust fit
                next[k] = fallback && !fallback->empty() && fallback->at<uchar>((int)k) &&
                          std::hypot(r[k].x, r[k].y) < maxRes;
                continue;
            }
            float mx = median(xs), my = median(ys);
            next[k] = std::hypot(r[k].x - mx, r[k].y - my) < tol && std::hypot(r[k].x, r[k].y) < maxRes;
        }
        ok.swap(next);
    }
    // residual field from accepted matches
    field.cell.assign(field.gw * field.gh, cv::Point2f(0, 0));
    std::vector<std::vector<float>> cx(field.gw * field.gh), cy(field.gw * field.gh);
    for (size_t k = 0; k < n; ++k) {
        if (!ok[k]) continue;
        int gx = std::clamp(int(pa[k].x / w * field.gw), 0, field.gw - 1);
        int gy = std::clamp(int(pa[k].y / h * field.gh), 0, field.gh - 1);
        cx[gy * field.gw + gx].push_back(r[k].x);
        cy[gy * field.gw + gx].push_back(r[k].y);
    }
    std::vector<char> has(field.gw * field.gh, 0);
    for (int c = 0; c < field.gw * field.gh; ++c)
        if (cx[c].size() >= 2) {
            field.cell[c] = cv::Point2f(median(cx[c]), median(cy[c]));
            has[c] = 1;
        }
    // fill empty cells from nearest filled ones (few iterations of averaging)
    for (int it = 0; it < 20; ++it) {
        bool any = false;
        std::vector<cv::Point2f> nc = field.cell;
        std::vector<char> nh = has;
        for (int y = 0; y < field.gh; ++y)
            for (int x = 0; x < field.gw; ++x) {
                int c = y * field.gw + x;
                if (has[c]) continue;
                cv::Point2f s(0, 0);
                int cnt = 0;
                for (int d = 0; d < 4; ++d) {
                    int xx = x + (d == 0) - (d == 1), yy = y + (d == 2) - (d == 3);
                    if (xx < 0 || yy < 0 || xx >= field.gw || yy >= field.gh) continue;
                    if (has[yy * field.gw + xx]) {
                        s += field.cell[yy * field.gw + xx];
                        ++cnt;
                    }
                }
                if (cnt) {
                    nc[c] = s / (float)cnt;
                    nh[c] = 1;
                    any = true;
                }
            }
        field.cell = nc;
        has = nh;
        if (!any) break;
    }
    return ok;
}

std::vector<PairMatch> matchImages(const std::vector<RegImage>& regs,
                                   const std::vector<InputImage>& inputs,
                                   const AnalyzeOptions& opt, const ProgressFn& progress,
                                   double p0, double p1) {
    const int n = (int)regs.size();
    std::vector<PairMatch> result;
    if (n < 2) return result;

    // --- candidate scoring on a subset of coarse descriptors
    const int subN = 800;
    std::vector<cv::Mat> sub(n);
    std::vector<Index> subIdx(n), full(n);
    for (int i = 0; i < n; ++i) {
        if (!regs[i].ok || regs[i].cdesc.rows < 8) continue;
        int step = std::max(1, regs[i].cdesc.rows / subN);
        for (int r = 0; r < regs[i].cdesc.rows; r += step) sub[i].push_back(regs[i].cdesc.row(r));
        subIdx[i].idx.reset(new cv::flann::Index(sub[i], cv::flann::KDTreeIndexParams(4)));
        full[i].idx.reset(new cv::flann::Index(regs[i].cdesc, cv::flann::KDTreeIndexParams(4)));
    }
    std::set<std::pair<int, int>> cand;
    std::vector<std::vector<std::pair<int, int>>> scores(n);
    for (int i = 0; i < n; ++i) {
        for (int j = i + 1; j < n; ++j) {
            if (sub[i].empty() || sub[j].empty()) continue;
            int s = ratioMatches(sub[j], *subIdx[i].idx, 0.8f, nullptr);
            scores[i].push_back({s, j});
            scores[j].push_back({s, i});
        }
        if (progress && !progress(p0 + (p1 - p0) * 0.2 * (i + 1) / n, "Finding overlaps"))
            return {};
    }
    const int topK = 7;
    for (int i = 0; i < n; ++i) {
        auto& s = scores[i];
        std::sort(s.begin(), s.end(), [](auto& a, auto& b) { return a.first > b.first; });
        for (int k = 0; k < (int)s.size() && k < topK; ++k) {
            if (s[k].first < 5) break;
            cand.insert({std::min(i, s[k].second), std::max(i, s[k].second)});
        }
    }
    for (int i = 0; i < n; ++i)
        for (int j = i + 1; j < n; ++j) {
            const auto &a = inputs[i], &b = inputs[j];
            if (a.gridRow >= 0 && b.gridRow >= 0 && std::abs(a.gridRow - b.gridRow) <= 1 &&
                std::abs(a.gridCol - b.gridCol) <= 1)
                cand.insert({i, j});
            if (a.sequence >= 0 && b.sequence >= 0 && std::abs(a.sequence - b.sequence) == 1)
                cand.insert({i, j});
        }

    std::vector<std::pair<int, int>> pairs(cand.begin(), cand.end());
    int done = 0;
    for (auto [i, j] : pairs) {
        ++done;
        if (progress &&
            !progress(p0 + (p1 - p0) * (0.2 + 0.8 * done / pairs.size()), "Matching photos"))
            return {};
        if (!full[i].idx || !full[j].idx) continue;
        const RegImage &A = regs[i], &B = regs[j];
        // 1) coarse: robust homography
        std::vector<std::pair<int, int>> m;
        ratioMatches(B.cdesc, *full[i].idx, 0.8f, &m);
        if (m.size() < 12) continue;
        std::vector<cv::Point2f> a, b;
        std::set<int> usedI;
        for (auto& [qj, ti] : m) {
            if (!usedI.insert(ti).second) continue;
            a.push_back(A.cpts[ti]);
            b.push_back(B.cpts[qj]);
        }
        if (a.size() < 12) continue;
        const double diag = std::hypot(A.width, A.height);
        const double maxRes = 0.02 * diag;  // tolerated parallax of non-flat paper
        double cthr = std::max(3.0 * std::max(A.coarseScale, B.coarseScale), 0.006 * diag);
        cv::Mat mask;
        cv::Mat Hc = cv::findHomography(a, b, cv::USAC_MAGSAC, cthr, mask, 10000, 0.9995);
        if (Hc.empty()) continue;
        cv::Matx33d H(Hc);
        if (!sanePolygon(H, A.width, A.height, B.width, B.height)) continue;
        ResidualField field;
        std::vector<char> cok = localConsistency(a, b, H, A.width, A.height, maxRes,
                                                 3.0 * std::max(A.coarseScale, B.coarseScale), field, &mask);
        int cin = (int)std::count(cok.begin(), cok.end(), 1);
        if (debugEnabled())
            fprintf(stderr, "pair %d-%d: raw %zu magsac %d local %d\n", i, j, a.size(),
                    cv::countNonZero(mask), cin);
        if (cin < 12 || cin < 0.06 * a.size()) continue;

        // 2) fine: guided matching around the (parallax corrected) prediction
        std::vector<cv::Point2f> fa, fb;
        double radius = std::max(5.0 * std::max(A.coarseScale, B.coarseScale), 16.0);
        auto predict = [&](const cv::Point2f& p, double& px, double& py) {
            cv::Vec3d q = H * cv::Vec3d(p.x, p.y, 1);
            if (q[2] <= 1e-9) return false;
            cv::Point2f d = field.at(p);
            px = q[0] / q[2] - d.x;
            py = q[1] / q[2] - d.y;
            return true;
        };
        guidedMatch(A, B, predict, radius, fa, fb);
        std::vector<cv::Point2f> ua = a, ub = b;
        std::vector<char> uok = cok;
        if (fa.size() >= 30) {
            ResidualField f2;
            std::vector<char> fok = localConsistency(fa, fb, H, A.width, A.height, maxRes,
                                                     2.5 * std::max(A.regScale, B.regScale), f2);
            if (std::count(fok.begin(), fok.end(), 1) >= 25) {
                ua = fa;
                ub = fb;
                uok = fok;
            }
        }
        int inl = (int)std::count(uok.begin(), uok.end(), 1);

        // spatially distributed subset of inliers
        const int G = 10, perCell = 6;
        std::vector<int> cellCount(G * G, 0);
        PairMatch pm;
        pm.i = i;
        pm.j = j;
        pm.H = H;
        pm.inliers = inl;
        for (int k = 0; k < (int)ua.size(); ++k) {
            if (!uok[k]) continue;
            int cx = std::min(G - 1, std::max(0, int(ua[k].x / A.width * G)));
            int cy = std::min(G - 1, std::max(0, int(ua[k].y / A.height * G)));
            if (cellCount[cy * G + cx]++ >= perCell) continue;
            pm.pi.emplace_back(ua[k].x, ua[k].y);
            pm.pj.emplace_back(ub[k].x, ub[k].y);
        }
        result.push_back(std::move(pm));
    }
    return result;
}

}  // namespace stitchscan
