#include "render.hpp"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <list>
#include <mutex>
#include <unordered_map>

namespace stitchscan {

namespace {

const float* lut8() {
    static float t[256];
    static std::once_flag once;
    std::call_once(once, [] {
        for (int v = 0; v < 256; ++v) t[v] = (float)srgbToLinear(v / 255.0);
    });
    return t;
}

const uchar* lutOut() {
    // linear [0,1] in 8192 steps -> sRGB 8 bit
    static uchar t[8193];
    static std::once_flag once;
    std::call_once(once, [] {
        for (int i = 0; i <= 8192; ++i)
            t[i] = cv::saturate_cast<uchar>(linearToSrgb(i / 8192.0) * 255.0 + 0.5);
    });
    return t;
}

inline uchar encode(float v) {
    int i = (int)(v * 8192.0f + 0.5f);
    return lutOut()[std::min(std::max(i, 0), 8192)];
}

// Local pixels-per-plane-unit of an image around pixel u.
double localPPU(const Alignment& A, int i, const cv::Point2d& u) {
    const ImageModel& im = A.images[i];
    const Intrinsics& K = A.groups[im.group].K;
    cv::Matx33d R = im.R();
    cv::Point2d a, b, c;
    if (!backprojectPt(K, R, im.t, u, a) || !backprojectPt(K, R, im.t, u + cv::Point2d(1, 0), b) ||
        !backprojectPt(K, R, im.t, u + cv::Point2d(0, 1), c))
        return 0;
    double area = std::abs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x));
    return area > 0 ? 1.0 / std::sqrt(area) : 0;
}

}  // namespace

void planeExtent(const Alignment& A, cv::Rect2d& bbox, double& nativePPU) {
    double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
    std::vector<double> ppus;
    for (int i = 0; i < (int)A.images.size(); ++i) {
        const ImageModel& im = A.images[i];
        if (!im.used) continue;
        const Intrinsics& K = A.groups[im.group].K;
        cv::Matx33d R = im.R();
        cv::Point2d ctr;
        if (!backprojectPt(K, R, im.t, {K.cx, K.cy}, ctr)) continue;
        double p = localPPU(A, i, {K.cx, K.cy});
        if (p > 0) ppus.push_back(p);
        const int N = 24;
        std::vector<cv::Point2d> pts;
        for (int k = 0; k < N; ++k) {
            double f = double(k) / N;
            pts.push_back({f * (im.width - 1), 0});
            pts.push_back({im.width - 1.0, f * (im.height - 1)});
            pts.push_back({(1 - f) * (im.width - 1), im.height - 1.0});
            pts.push_back({0, (1 - f) * (im.height - 1)});
        }
        double maxR = 3.0 * std::hypot(im.width, im.height) / std::max(p, 1e-12);
        for (auto& u : pts) {
            cv::Point2d X;
            if (!backprojectPt(K, R, im.t, u, X)) continue;
            if (std::hypot(X.x - ctr.x, X.y - ctr.y) > maxR) continue;
            x0 = std::min(x0, X.x);
            y0 = std::min(y0, X.y);
            x1 = std::max(x1, X.x);
            y1 = std::max(y1, X.y);
        }
    }
    bbox = cv::Rect2d(x0, y0, std::max(0.0, x1 - x0), std::max(0.0, y1 - y0));
    if (ppus.empty()) {
        nativePPU = 1;
        return;
    }
    std::nth_element(ppus.begin(), ppus.begin() + ppus.size() / 2, ppus.end());
    nativePPU = ppus[ppus.size() / 2];
}

std::vector<cv::Rect> footprints(const Alignment& A, const OutputFrame& F) {
    std::vector<cv::Rect> out(A.images.size());
    for (int i = 0; i < (int)A.images.size(); ++i) {
        const ImageModel& im = A.images[i];
        if (!im.used) continue;
        const Intrinsics& K = A.groups[im.group].K;
        cv::Matx33d R = im.R();
        double meshMax = 0;
        if (!im.meshX.empty()) {
            double a, b, c, d;
            cv::minMaxLoc(im.meshX, &a, &b);
            cv::minMaxLoc(im.meshY, &c, &d);
            meshMax = std::max(std::max(std::abs(a), std::abs(b)), std::max(std::abs(c), std::abs(d)));
        }
        double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
        const int N = 32;
        for (int k = 0; k <= N; ++k) {
            double f = double(k) / N;
            cv::Point2d us[4] = {{f * (im.width - 1), 0},
                                 {im.width - 1.0, f * (im.height - 1)},
                                 {f * (im.width - 1), im.height - 1.0},
                                 {0, f * (im.height - 1)}};
            for (auto& u : us) {
                cv::Point2d X;
                if (!backprojectPt(K, R, im.t, u, X)) continue;
                cv::Point2d p = F.fromPlane(X.x, X.y);
                x0 = std::min(x0, p.x);
                y0 = std::min(y0, p.y);
                x1 = std::max(x1, p.x);
                y1 = std::max(y1, p.y);
            }
        }
        if (x1 < x0) continue;
        double m = meshMax * F.ppu + 8;
        x0 = std::max(x0 - m, -1.0);
        y0 = std::max(y0 - m, -1.0);
        x1 = std::min(x1 + m, F.width + 1.0);
        y1 = std::min(y1 + m, F.height + 1.0);
        if (x1 <= x0 || y1 <= y0) continue;
        out[i] = cv::Rect((int)std::floor(x0), (int)std::floor(y0), (int)std::ceil(x1 - x0) + 1,
                          (int)std::ceil(y1 - y0) + 1);
    }
    return out;
}

void renderTile(const Alignment& A, const std::vector<const SourceImage*>& src,
                const std::vector<cv::Rect>& fps, const OutputFrame& F, const cv::Rect& tile,
                const BlendConfig& cfg, cv::Mat& lin, cv::Mat& cov) {
    lin.create(tile.size(), CV_32FC3);
    lin.setTo(cv::Scalar::all(0));
    cov.create(tile.size(), CV_32F);
    cov.setTo(0);
    const int S = 8;
    const int gw = tile.width / S + 2, gh = tile.height / S + 2;
    const float* L8 = lut8();

    // coarse plane coordinates
    std::vector<cv::Point2d> Xs(gw * gh);
    for (int gy = 0; gy < gh; ++gy)
        for (int gx = 0; gx < gw; ++gx) Xs[gy * gw + gx] = F.toPlane(tile.x + gx * S, tile.y + gy * S);

    cv::Mat mapx(tile.size(), CV_32F), mapy(tile.size(), CV_32F), warped;
    // coarse channels: 0 mx, 1 my, 2 weight, 3..5 gain multipliers
    std::vector<float> co(gw * gh * 6);

    auto interpRow = [&](int ch, int y, float* out) {
        int gy = y / S;
        float fy = float(y - gy * S) / S;
        const int stride = 6;
        for (int x = 0; x < tile.width; ++x) {
            int gx = x / S;
            float fx = float(x - gx * S) / S;
            const float* a = &co[(gy * gw + gx) * stride];
            const float* b = a + stride;
            const float* c = a + gw * stride;
            const float* d = c + stride;
            out[x] = (1 - fy) * ((1 - fx) * a[ch] + fx * b[ch]) + fy * ((1 - fx) * c[ch] + fx * d[ch]);
        }
    };

    std::vector<float> wrow(tile.width), g0(tile.width), g1(tile.width), g2(tile.width);
    // Pass 1: warp every contributing view; keep its pixels, blend weight,
    // a smooth reference score and its gain corrected luminance.
    struct View {
        cv::Mat warped;
        bool is8 = true;
        std::vector<float> co;  // coarse channels (gains)
        cv::Mat W, Rs, L;       // blend weight, reference score, luminance
    };
    std::vector<View> views;
    for (int i = 0; i < (int)A.images.size(); ++i) {
        if (!src[i] || fps[i].empty() || (fps[i] & tile).empty()) continue;
        const ImageModel& im = A.images[i];
        const CameraGroup& grp = A.groups[im.group];
        const SourceImage& S_ = *src[i];
        cv::Matx33d R = im.R();
        const double hd = 0.5 * std::hypot(im.width, im.height);
        const double minWH = std::min(im.width, im.height);
        bool any = false;
        for (int k = 0; k < gw * gh; ++k) {
            float* c = &co[k * 6];
            cv::Point2d u;
            if (!planeToImage(A, i, R, Xs[k].x, Xs[k].y, u) || !std::isfinite(u.x) || !std::isfinite(u.y)) {
                c[0] = c[1] = -1e6f;
                c[2] = 0;
                c[3] = c[4] = c[5] = 1;
                continue;
            }
            c[0] = float((u.x + 0.5) / S_.scale - 0.5);
            c[1] = float((u.y + 0.5) / S_.scale - 0.5);
            double e = std::min(std::min(u.x, im.width - 1 - u.x), std::min(u.y, im.height - 1 - u.y)) / minWH;
            double fe = std::clamp(e / 0.06, 0.0, 1.0);
            fe = fe * fe * (3 - 2 * fe);
            double r2 = (std::pow(u.x - grp.K.cx, 2) + std::pow(u.y - grp.K.cy, 2)) / (hd * hd);
            double w = fe * (1 - 0.5 * r2) * im.weight;
            w = w > 0 ? std::pow(w, cfg.power) : 0;
            if (cfg.glare && !im.glare.empty()) {
                double g = sampleGrid<float>(im.glare, u.x, u.y, im.width, im.height);
                w *= std::exp(-g / 0.08);
            }
            c[2] = (float)w;
            if (w > 0) any = true;
            for (int ch = 0; ch < 3; ++ch)
                c[3 + ch] = cfg.gains ? (float)std::exp(-logGain(im, grp, ch, u.x, u.y)) : 1.f;
        }
        if (!any) continue;
        for (int y = 0; y < tile.height; ++y) {
            interpRow(0, y, mapx.ptr<float>(y));
            interpRow(1, y, mapy.ptr<float>(y));
        }
        View v;
        cv::remap(S_.img, v.warped, mapx, mapy, cfg.interpolation, cv::BORDER_CONSTANT);
        v.is8 = S_.img.depth() == CV_8U;
        v.co = co;
        v.W.create(tile.size(), CV_32F);
        v.Rs.create(tile.size(), CV_32F);
        v.L.create(tile.size(), CV_32F);
        const float sw = S_.img.cols - 0.5f, sh = S_.img.rows - 0.5f;
        for (int y = 0; y < tile.height; ++y) {
            interpRow(2, y, wrow.data());
            interpRow(3, y, g0.data());
            interpRow(4, y, g1.data());
            interpRow(5, y, g2.data());
            const float* mx = mapx.ptr<float>(y);
            const float* my = mapy.ptr<float>(y);
            float* W = v.W.ptr<float>(y);
            float* Rs = v.Rs.ptr<float>(y);
            float* L = v.L.ptr<float>(y);
            for (int x = 0; x < tile.width; ++x) {
                float w = wrow[x];
                if (w <= 0 || mx[x] < -0.5f || my[x] < -0.5f || mx[x] > sw || my[x] > sh) {
                    W[x] = Rs[x] = 0;
                    L[x] = 0;
                    continue;
                }
                Rs[x] = w;
                float v0, v1, v2;
                if (v.is8) {
                    const uchar* p = v.warped.ptr<uchar>(y) + 3 * x;
                    // near saturation: clipped highlights carry no information
                    int pm = std::max(p[0], std::max(p[1], p[2]));
                    if (pm > 235) w *= std::max(0.01f, 1.f - (pm - 235) / 20.f);
                    v0 = L8[p[0]];
                    v1 = L8[p[1]];
                    v2 = L8[p[2]];
                } else {
                    const float* p = v.warped.ptr<float>(y) + 3 * x;
                    v0 = std::max(p[0], 0.f);
                    v1 = std::max(p[1], 0.f);
                    v2 = std::max(p[2], 0.f);
                }
                W[x] = w;
                L[x] = 0.11f * v0 * g0[x] + 0.59f * v1 * g1[x] + 0.30f * v2 * g2[x];
            }
        }
        views.push_back(std::move(v));
    }

    // Pass 2a: soft minimum over views (glare is additive): prefer darker
    // views, on slightly smoothed luminance
    if (cfg.glare && cfg.softMin > 0) {
        const float beta = (float)cfg.softMin;
        cv::Mat lumB;
        for (auto& v : views) {
            // smoothing keeps text edges from being biased towards the darker view
            cv::blur(v.L, lumB, cv::Size(9, 9), cv::Point(-1, -1), cv::BORDER_REPLICATE);
            for (int y = 0; y < tile.height; ++y) {
                const float* o = lumB.ptr<float>(y);
                float* W = v.W.ptr<float>(y);
                for (int x = 0; x < tile.width; ++x)
                    if (W[x] > 0) W[x] *= std::exp(-beta * std::log(std::max(o[x], 0.f) + 0.02f));
            }
        }
    }

    // Pass 2b: consensus. Where views still disagree locally (paper that
    // moved or bent between photos), averaging - and the soft minimum even
    // more - shows content twice. There only the reference view (smooth best
    // weight) is used; where views agree, blending is unchanged.
    if (cfg.consensus && views.size() > 1) {
        const int n = (int)views.size();
        cv::Mat ref(tile.size(), CV_8U, cv::Scalar(255));
        for (int y = 0; y < tile.height; ++y) {
            uchar* r = ref.ptr<uchar>(y);
            for (int x = 0; x < tile.width; ++x) {
                float best = 0;
                for (int k = 0; k < n && k < 255; ++k) {
                    float s_ = views[k].Rs.at<float>(y, x);
                    if (s_ > best) {
                        best = s_;
                        r[x] = (uchar)k;
                    }
                }
            }
        }
        // compare local structure, not brightness: luminance relative to its
        // surroundings. Glare/exposure change the brightness, a shifted copy
        // of text changes the structure.
        std::vector<cv::Mat> Ls(n);
        cv::Mat Bk;
        for (int k = 0; k < n; ++k) {
            cv::blur(views[k].L, Ls[k], cv::Size(3, 3), cv::Point(-1, -1), cv::BORDER_REPLICATE);
            cv::blur(views[k].L, Bk, cv::Size(17, 17), cv::Point(-1, -1), cv::BORDER_REPLICATE);
            for (int y = 0; y < tile.height; ++y) {
                float* l = Ls[k].ptr<float>(y);
                const float* bb = Bk.ptr<float>(y);
                for (int x = 0; x < tile.width; ++x) l[x] = (l[x] - bb[x]) / (bb[x] + 0.03f);
            }
        }
        cv::Mat D(tile.size(), CV_32F), Dd;
        const cv::Mat se = cv::getStructuringElement(cv::MORPH_RECT, {7, 7});
        const float t0 = 0.12f, t1 = 0.30f;
        for (int k = 0; k < n; ++k) {
            for (int y = 0; y < tile.height; ++y) {
                const uchar* r = ref.ptr<uchar>(y);
                const float* lk = Ls[k].ptr<float>(y);
                float* d = D.ptr<float>(y);
                for (int x = 0; x < tile.width; ++x) {
                    if (r[x] == 255 || r[x] == k) {
                        d[x] = 0;
                        continue;
                    }
                    float lr = Ls[r[x]].at<float>(y, x);
                    d[x] = std::abs(lk[x] - lr);
                }
            }
            // spread over the neighbourhood of the conflicting strokes
            cv::dilate(D, Dd, se, cv::Point(-1, -1), 1, cv::BORDER_REPLICATE);
            cv::blur(Dd, Dd, cv::Size(9, 9), cv::Point(-1, -1), cv::BORDER_REPLICATE);
            for (int y = 0; y < tile.height; ++y) {
                const uchar* r = ref.ptr<uchar>(y);
                const float* d = Dd.ptr<float>(y);
                float* W = views[k].W.ptr<float>(y);
                for (int x = 0; x < tile.width; ++x) {
                    if (r[x] == k || W[x] <= 0) continue;
                    float f = std::clamp((t1 - d[x]) / (t1 - t0), 0.f, 1.f);
                    W[x] *= f;
                }
            }
        }
    }

    // Pass 3: accumulate
    for (auto& v : views) {
        co.swap(v.co);  // interpRow reads the gains of this view
        for (int y = 0; y < tile.height; ++y) {
            interpRow(3, y, g0.data());
            interpRow(4, y, g1.data());
            interpRow(5, y, g2.data());
            const float* W = v.W.ptr<float>(y);
            float* lo = lin.ptr<float>(y);
            float* cv_ = cov.ptr<float>(y);
            for (int x = 0; x < tile.width; ++x) {
                float w = W[x];
                if (w <= 0) continue;
                float v0, v1, v2;
                if (v.is8) {
                    const uchar* p = v.warped.ptr<uchar>(y) + 3 * x;
                    v0 = L8[p[0]];
                    v1 = L8[p[1]];
                    v2 = L8[p[2]];
                } else {
                    const float* p = v.warped.ptr<float>(y) + 3 * x;
                    v0 = std::max(p[0], 0.f);
                    v1 = std::max(p[1], 0.f);
                    v2 = std::max(p[2], 0.f);
                }
                lo[3 * x] += w * v0 * g0[x];
                lo[3 * x + 1] += w * v1 * g1[x];
                lo[3 * x + 2] += w * v2 * g2[x];
                cv_[x] += w;
            }
        }
        co.swap(v.co);
    }

    // normalize and apply world illumination
    const Illumination& I = A.illum;
    bool illum = cfg.illumination && I.valid && !I.logField.empty();
    if (illum) {
        for (int k = 0; k < gw * gh; ++k) {
            double gx = (Xs[k].x - I.gridOrigin.x) / I.cell, gy = (Xs[k].y - I.gridOrigin.y) / I.cell;
            gx = std::clamp(gx, 0.0, I.logField.cols - 1.0);
            gy = std::clamp(gy, 0.0, I.logField.rows - 1.0);
            int x0 = std::min((int)gx, std::max(I.logField.cols - 2, 0));
            int y0 = std::min((int)gy, std::max(I.logField.rows - 2, 0));
            int x1 = std::min(x0 + 1, I.logField.cols - 1), y1 = std::min(y0 + 1, I.logField.rows - 1);
            double fx = gx - x0, fy = gy - y0;
            for (int ch = 0; ch < 3; ++ch) {
                auto at = [&](int yy, int xx) { return (double)I.logField.at<cv::Vec3f>(yy, xx)[ch]; };
                double v = (1 - fy) * ((1 - fx) * at(y0, x0) + fx * at(y0, x1)) +
                           fy * ((1 - fx) * at(y1, x0) + fx * at(y1, x1));
                co[k * 6 + 3 + ch] = (float)std::exp(-v);
            }
        }
    }
    for (int y = 0; y < tile.height; ++y) {
        if (illum) {
            interpRow(3, y, g0.data());
            interpRow(4, y, g1.data());
            interpRow(5, y, g2.data());
        }
        float* lo = lin.ptr<float>(y);
        const float* c = cov.ptr<float>(y);
        float* cw = cov.ptr<float>(y);
        for (int x = 0; x < tile.width; ++x) {
            if (!(c[x] > 1e-20f)) {
                cw[x] = 0;
                lo[3 * x] = lo[3 * x + 1] = lo[3 * x + 2] = 0;
                continue;
            }
            float inv = 1.f / c[x];
            lo[3 * x] *= inv * (illum ? g0[x] : 1.f);
            lo[3 * x + 1] *= inv * (illum ? g1[x] : 1.f);
            lo[3 * x + 2] *= inv * (illum ? g2[x] : 1.f);
        }
    }
}

void toneMap(const Alignment& A, ColorMode mode, const cv::Mat& lin, const cv::Mat& cov,
             cv::Mat& out8) {
    const Illumination& I = A.illum;
    out8.create(lin.size(), CV_8UC3);
    // after illumination division paper is ~1.0 (valid) or ~whiteLevel (invalid)
    double base = I.valid ? 1.0 : std::max(I.whiteLevel, 1e-3);
    double m[3];
    double pmax = std::max(std::max(I.paper[0], I.paper[1]), std::max(I.paper[2], 1e-6));
    for (int c = 0; c < 3; ++c) {
        if (mode == ColorMode::TrueColor) {
            double tint = I.valid ? I.paper[c] / pmax : 1.0;
            m[c] = 0.93 * tint / base;
        } else {
            m[c] = 1.0 / base;
        }
    }
    // scan look levels (linear): black -> 0, 0.9 -> 1
    double black = std::clamp(I.blackLevel * 0.85, 0.0, 0.4), white = 0.88;
    float fill[3];
    for (int c = 0; c < 3; ++c)
        fill[c] = mode == ColorMode::TrueColor ? float(m[c] * base) : 1.f;
    for (int y = 0; y < lin.rows; ++y) {
        const float* l = lin.ptr<float>(y);
        const float* c = cov.ptr<float>(y);
        uchar* o = out8.ptr<uchar>(y);
        for (int x = 0; x < lin.cols; ++x) {
            for (int ch = 0; ch < 3; ++ch) {
                float v = c[x] > 0 ? float(l[3 * x + ch] * m[ch]) : fill[ch];
                if (mode == ColorMode::ScanLook && c[x] > 0) {
                    v = float((v - black) / (white - black));
                }
                o[3 * x + ch] = encode(v);
            }
        }
    }
}

void renderFrame(const Alignment& A, const std::vector<const SourceImage*>& src,
                 const OutputFrame& F, const BlendConfig& cfg, cv::Mat& lin, cv::Mat& cov,
                 int threads) {
    lin.create(F.height, F.width, CV_32FC3);
    cov.create(F.height, F.width, CV_32F);
    auto fps = footprints(A, F);
    const int T = 256;
    std::vector<cv::Rect> tiles;
    for (int y = 0; y < F.height; y += T)
        for (int x = 0; x < F.width; x += T)
            tiles.emplace_back(x, y, std::min(T, F.width - x), std::min(T, F.height - y));
    cv::parallel_for_(
        cv::Range(0, (int)tiles.size()),
        [&](const cv::Range& r) {
            for (int k = r.start; k < r.end; ++k) {
                cv::Mat l, c;
                renderTile(A, src, fps, F, tiles[k], cfg, l, c);
                l.copyTo(lin(tiles[k]));
                c.copyTo(cov(tiles[k]));
            }
        },
        threads);
}

// ------------------------------------------------------------------ full render

namespace {

class ImageCache {
public:
    ImageCache(const Alignment& A, std::vector<int> levels, size_t budget)
        : A_(A), levels_(std::move(levels)), budget_(budget) {}

    const SourceImage* get(int i, std::string& err) {
        auto it = map_.find(i);
        if (it != map_.end()) {
            lru_.remove(i);
            lru_.push_front(i);
            return &it->second;
        }
        cv::Mat img = cv::imread(A_.images[i].path, cv::IMREAD_COLOR);
        if (img.empty()) {
            err = "cannot read " + A_.images[i].path;
            return nullptr;
        }
        if (img.cols != A_.images[i].width || img.rows != A_.images[i].height) {
            err = "image size changed: " + A_.images[i].path;
            return nullptr;
        }
        SourceImage s;
        int L = levels_[i];
        if (L > 0) {
            cv::resize(img, s.img, cv::Size(), 1.0 / (1 << L), 1.0 / (1 << L), cv::INTER_AREA);
        } else {
            s.img = img;
        }
        s.scale = double(img.cols) / s.img.cols;
        bytes_ += s.img.total() * s.img.elemSize();
        map_[i] = std::move(s);
        lru_.push_front(i);
        return &map_[i];
    }

    void trim(const std::vector<char>& keep) {
        while (bytes_ > budget_ && !lru_.empty()) {
            // evict least recently used image that is not needed now
            auto it = lru_.end();
            bool found = false;
            while (it != lru_.begin()) {
                --it;
                if (!keep[*it]) {
                    found = true;
                    break;
                }
            }
            if (!found) break;
            int i = *it;
            lru_.erase(it);
            bytes_ -= map_[i].img.total() * map_[i].img.elemSize();
            map_.erase(i);
        }
    }

private:
    const Alignment& A_;
    std::vector<int> levels_;
    size_t budget_;
    size_t bytes_ = 0;
    std::unordered_map<int, SourceImage> map_;
    std::list<int> lru_;
};

}  // namespace

RenderResult render(const std::string& alignmentPath, const RenderOptions& opt,
                    const ProgressFn& progress) {
    RenderResult res;
    Alignment A;
    if (!loadAlignment(A, alignmentPath)) {
        res.error = "cannot load alignment " + alignmentPath;
        return res;
    }
    const Layout& L = A.layout;
    OutputFrame F;
    double pw, ph;
    if (opt.crop && L.width > 0) {
        F.origin = L.origin;
        F.theta = L.theta;
        pw = L.width;
        ph = L.height;
    } else {
        F.origin = L.fullOrigin;
        F.theta = L.theta;
        pw = L.fullWidth;
        ph = L.fullHeight;
    }
    double ppu = L.nativePPU * (opt.scale > 0 ? opt.scale : 1.0);
    double mp = pw * ph * ppu * ppu / 1e6;
    if (opt.maxMegapixels > 0 && mp > opt.maxMegapixels) ppu *= std::sqrt(opt.maxMegapixels / mp);
    const double maxDim = 65000;
    if (std::max(pw, ph) * ppu > maxDim) ppu = maxDim / std::max(pw, ph);
    F.ppu = ppu;
    // rotation by multiples of 90 degrees (clockwise)
    int r90 = ((opt.rotate90 % 4) + 4) % 4;
    for (int k = 0; k < r90; ++k) {
        // new origin = old origin + Rot(theta) * (0, ph); theta -= 90deg; swap
        double c = std::cos(F.theta), s = std::sin(F.theta);
        F.origin += cv::Point2d(-s * ph, c * ph);
        F.theta -= CV_PI / 2;
        std::swap(pw, ph);
    }
    F.width = std::max(1, (int)std::lround(pw * ppu));
    F.height = std::max(1, (int)std::lround(ph * ppu));
    res.width = F.width;
    res.height = F.height;
    res.pixelsPerUnit = ppu;
    double mpu = opt.knownWidthMM > 0 ? opt.knownWidthMM / 1000.0 / pw : L.metersPerUnit;
    if (mpu > 0) res.dpi = ppu / mpu * 0.0254;
    // never allocate absurd outputs (a broken alignment must not take the device down)
    if (double(F.width) * F.height > 2.5e9) {
        res.error = "The output would be too large. Please lower the output size.";
        return res;
    }

    cv::Mat out;
    try {
        out.create(F.height, F.width, CV_8UC3);
    } catch (const cv::Exception&) {
        res.error = "not enough memory for a " + std::to_string(F.width) + " x " +
                    std::to_string(F.height) + " image";
        return res;
    }

    auto fps = footprints(A, F);
    std::vector<int> levels(A.images.size(), 0);
    for (int i = 0; i < (int)A.images.size(); ++i) {
        if (!A.images[i].used) continue;
        const auto& K = A.groups[A.images[i].group].K;
        double rho = localPPU(A, i, {K.cx, K.cy}) / ppu;  // source px per output px
        int lv = 0;
        while (rho >= 2.5 && lv < 5) {
            rho /= 2;
            ++lv;
        }
        levels[i] = lv;
    }
    ImageCache cache(A, levels, opt.cacheBytes);

    BlendConfig cfg;
    cfg.illumination = true;
    cfg.interpolation = cv::INTER_CUBIC;
    const bool sharpen = opt.sharpen && opt.colorMode == ColorMode::ScanLook;
    const int pad = sharpen ? 4 : 0;
    const int T = 512;
    int threads = resolveThreads(opt.threads);

    for (int y0 = 0; y0 < F.height; y0 += T) {
        if (progress && !progress(double(y0) / F.height * 0.95, "Rendering")) {
            res.error = "cancelled";
            return res;
        }
        cv::Rect strip(0, y0 - pad, F.width, std::min(T, F.height - y0) + 2 * pad);
        std::vector<char> need(A.images.size(), 0);
        std::vector<const SourceImage*> src(A.images.size(), nullptr);
        for (int i = 0; i < (int)A.images.size(); ++i)
            if (A.images[i].used && !fps[i].empty() && !(fps[i] & strip).empty()) need[i] = 1;
        cache.trim(need);
        for (int i = 0; i < (int)A.images.size(); ++i) {
            if (!need[i]) continue;
            std::string err;
            src[i] = cache.get(i, err);
            if (!src[i]) {
                res.error = err;
                return res;
            }
        }
        std::vector<cv::Rect> tiles;
        for (int x0 = 0; x0 < F.width; x0 += T)
            tiles.emplace_back(x0, y0, std::min(T, F.width - x0), std::min(T, F.height - y0));
        cv::parallel_for_(
            cv::Range(0, (int)tiles.size()),
            [&](const cv::Range& r) {
                for (int k = r.start; k < r.end; ++k) {
                    cv::Rect t = tiles[k];
                    cv::Rect padded(t.x - pad, t.y - pad, t.width + 2 * pad, t.height + 2 * pad);
                    cv::Mat lin, cov, o8;
                    renderTile(A, src, fps, F, padded, cfg, lin, cov);
                    toneMap(A, opt.colorMode, lin, cov, o8);
                    if (sharpen) {
                        cv::Mat blur;
                        cv::GaussianBlur(o8, blur, cv::Size(0, 0), 1.0);
                        cv::addWeighted(o8, 1.6, blur, -0.6, 0, o8);
                    }
                    o8(cv::Rect(pad, pad, t.width, t.height)).copyTo(out(t));
                }
            },
            threads);
    }

    if (progress && !progress(0.96, "Saving")) {
        res.error = "cancelled";
        return res;
    }
    std::vector<int> params;
    std::string lower = opt.outPath;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    bool png = lower.size() > 4 && lower.substr(lower.size() - 4) == ".png";
    if (png) params = {cv::IMWRITE_PNG_COMPRESSION, 3};
    else params = {cv::IMWRITE_JPEG_QUALITY, opt.jpegQuality};
    if (!opt.outPath.empty() && !cv::imwrite(opt.outPath, out, params)) {
        res.error = "cannot write " + opt.outPath;
        return res;
    }
    if (!opt.tilesPath.empty()) {
        if (progress && !progress(0.98, "Preparing viewer")) {
            res.error = "cancelled";
            return res;
        }
        std::string err;
        if (!writeTilePyramid(out, opt.tilesPath, 512, 85, threads, err)) {
            res.error = err;
            return res;
        }
    }
    if (!opt.previewPath.empty()) {
        double s = std::min(1.0, double(opt.previewMaxDim) / std::max(F.width, F.height));
        cv::Mat pv;
        cv::resize(out, pv, cv::Size(), s, s, cv::INTER_AREA);
        cv::imwrite(opt.previewPath, pv, {cv::IMWRITE_JPEG_QUALITY, 88});
    }
    if (progress) progress(1.0, "Done");
    res.ok = true;
    return res;
}

}  // namespace stitchscan
