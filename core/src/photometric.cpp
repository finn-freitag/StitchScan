// Photometric model:
//  1. per-image gain fields (exposure, white balance drift, vignetting and
//     shadows that move with the camera) from overlap ratios,
//  2. glare maps (specular highlights that only appear in some views),
//  3. world illumination field (light falloff/shadows fixed on the paper),
//     estimated from the paper background of a preview mosaic.
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "photometric.hpp"
#include "sparse.hpp"

namespace stitchscan {

namespace {

inline cv::Vec3f sampleBilinear(const cv::Mat& m, double x, double y) {
    int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
    double fx = x - x0, fy = y - y0;
    const cv::Vec3f& a = m.at<cv::Vec3f>(y0, x0);
    const cv::Vec3f& b = m.at<cv::Vec3f>(y0, x0 + 1);
    const cv::Vec3f& c = m.at<cv::Vec3f>(y0 + 1, x0);
    const cv::Vec3f& d = m.at<cv::Vec3f>(y0 + 1, x0 + 1);
    return (a * (1 - fx) + b * fx) * (1 - fy) + (c * (1 - fx) + d * fx) * fy;
}

inline float lum(const cv::Vec3f& v) { return 0.0722f * v[0] + 0.7152f * v[1] + 0.2126f * v[2]; }

struct Sample {
    int img;
    cv::Point2d u;     // full-res pixel
    cv::Vec3f v;       // linear BGR
};

}  // namespace

void solvePhotometric(Alignment& A, const std::vector<RegImage>& regs, const AnalyzeOptions& opt,
                      const cv::Rect2d& bbox) {
    const int n = (int)A.images.size();
    const int G = (int)A.groups.size();
    for (auto& im : A.images) {
        im.gainA = cv::Vec3d(0, 0, 0);
        im.gainB = cv::Vec<double, kGainTerms>::all(0);
        im.glare.release();
    }

    // blurred small images + gradient magnitude for edge rejection
    std::vector<cv::Mat> blur(n), grad(n);
    for (int i = 0; i < n; ++i) {
        if (!A.images[i].used) continue;
        cv::GaussianBlur(regs[i].small, blur[i], cv::Size(0, 0), 1.2);
        cv::Mat l;
        cv::transform(blur[i], l, cv::Matx13f(0.0722f, 0.7152f, 0.2126f));
        cv::Mat gx, gy;
        cv::Sobel(l, gx, CV_32F, 1, 0, 3, 1.0 / 8);
        cv::Sobel(l, gy, CV_32F, 0, 1, 3, 1.0 / 8);
        cv::magnitude(gx, gy, grad[i]);
        cv::divide(grad[i], l + 1e-3, grad[i]);
    }

    // plane sample grid
    const int target = 50000;
    double step = std::sqrt(bbox.area() / target);
    int sx = std::max(2, (int)(bbox.width / step)), sy = std::max(2, (int)(bbox.height / step));
    std::vector<std::vector<Sample>> points;
    points.reserve(sx * sy);
    std::vector<cv::Matx33d> Rs(n);
    for (int i = 0; i < n; ++i)
        if (A.images[i].used) Rs[i] = A.images[i].R();
    for (int y = 0; y < sy; ++y)
        for (int x = 0; x < sx; ++x) {
            double X = bbox.x + (x + 0.5) * bbox.width / sx;
            double Y = bbox.y + (y + 0.5) * bbox.height / sy;
            std::vector<Sample> s;
            for (int i = 0; i < n; ++i) {
                if (!A.images[i].used) continue;
                cv::Point2d u;
                if (!planeToImage(A, i, Rs[i], X, Y, u)) continue;
                double us = (u.x + 0.5) / regs[i].smallScale - 0.5;
                double vs = (u.y + 0.5) / regs[i].smallScale - 0.5;
                if (us < 3 || vs < 3 || us > blur[i].cols - 4 || vs > blur[i].rows - 4) continue;
                if (grad[i].at<float>((int)vs, (int)us) > 0.08f) continue;
                cv::Vec3f v = sampleBilinear(blur[i], us, vs);
                if (v[0] > 0.9f || v[1] > 0.9f || v[2] > 0.9f) continue;
                if (v[0] < 0.004f || v[1] < 0.004f || v[2] < 0.004f) continue;
                s.push_back({i, u, v});
            }
            if (s.size() >= 2) points.push_back(std::move(s));
        }

    // unknowns: per image a(3) b(5); per group v1 v2
    const int NS = 3 + kGainTerms;
    const int U = NS * n + 2 * G;
    auto basis = [&](int i, const cv::Point2d& u, double* phi, double* r) {
        const auto& im = A.images[i];
        const auto& K = A.groups[im.group].K;
        double uu = u.x / (im.width - 1) * 2 - 1, vv = u.y / (im.height - 1) * 2 - 1;
        gainBasis(uu, vv, phi);
        double hd2 = 0.25 * (double(im.width) * im.width + double(im.height) * im.height);
        double r2 = (std::pow(u.x - K.cx, 2) + std::pow(u.y - K.cy, 2)) / hd2;
        r[0] = r2;
        r[1] = r2 * r2;
    };

    std::vector<double> sol(U, 0);
    std::vector<int> eqCount(n, 0);
    for (auto& p : points)
        for (auto& s : p) eqCount[s.img]++;

    const double delta = 0.04;
    for (int iter = 0; iter < 4; ++iter) {
        cv::Mat M = cv::Mat::zeros(U, U, CV_64F), b = cv::Mat::zeros(U, 1, CV_64F);
        auto addEq = [&](const int* idx, const double* c, int k, double rhs, double w) {
            for (int a = 0; a < k; ++a) {
                b.at<double>(idx[a]) += w * c[a] * rhs;
                for (int bb = 0; bb < k; ++bb) M.at<double>(idx[a], idx[bb]) += w * c[a] * c[bb];
            }
        };
        for (auto& p : points) {
            for (size_t a = 0; a < p.size(); ++a)
                for (size_t bq = a + 1; bq < p.size(); ++bq) {
                    const Sample &si = p[a], &sj = p[bq];
                    double phi_i[kGainTerms], phi_j[kGainTerms], r_i[2], r_j[2];
                    basis(si.img, si.u, phi_i, r_i);
                    basis(sj.img, sj.u, phi_j, r_j);
                    int gi = A.images[si.img].group, gj = A.images[sj.img].group;
                    for (int c = 0; c < 3; ++c) {
                        int idx[32];
                        double co[32];
                        int k = 0;
                        idx[k] = NS * si.img + c;
                        co[k++] = 1;
                        idx[k] = NS * sj.img + c;
                        co[k++] = -1;
                        for (int q = 0; q < kGainTerms; ++q) {
                            idx[k] = NS * si.img + 3 + q;
                            co[k++] = phi_i[q];
                            idx[k] = NS * sj.img + 3 + q;
                            co[k++] = -phi_j[q];
                        }
                        // vignetting (same group terms combine)
                        double vg[2][2] = {{r_i[0], r_i[1]}, {-r_j[0], -r_j[1]}};
                        if (gi == gj) {
                            idx[k] = NS * n + 2 * gi;
                            co[k++] = vg[0][0] + vg[1][0];
                            idx[k] = NS * n + 2 * gi + 1;
                            co[k++] = vg[0][1] + vg[1][1];
                        } else {
                            idx[k] = NS * n + 2 * gi;
                            co[k++] = vg[0][0];
                            idx[k] = NS * n + 2 * gi + 1;
                            co[k++] = vg[0][1];
                            idx[k] = NS * n + 2 * gj;
                            co[k++] = vg[1][0];
                            idx[k] = NS * n + 2 * gj + 1;
                            co[k++] = vg[1][1];
                        }
                        double rhs = std::log(si.v[c]) - std::log(sj.v[c]);
                        double w = 1;
                        if (iter > 0) {
                            double pred = 0;
                            for (int q = 0; q < k; ++q) pred += co[q] * sol[idx[q]];
                            double e = std::abs(pred - rhs);
                            w = e <= delta ? 1 : delta / e;
                        }
                        addEq(idx, co, k, rhs, w);
                    }
                }
        }
        // regularization
        for (int i = 0; i < n; ++i) {
            double lb = 0.02 * std::max(eqCount[i], 1);
            for (int q = 0; q < kGainTerms; ++q) M.at<double>(NS * i + 3 + q, NS * i + 3 + q) += lb;
            for (int c = 0; c < 3; ++c) M.at<double>(NS * i + c, NS * i + c) += 1e-6;
            if (!A.images[i].used)
                for (int q = 0; q < NS; ++q) M.at<double>(NS * i + q, NS * i + q) += 1;
        }
        for (int g = 0; g < G; ++g) {
            M.at<double>(NS * n + 2 * g, NS * n + 2 * g) += 1.0;
            M.at<double>(NS * n + 2 * g + 1, NS * n + 2 * g + 1) += 1.0;
        }
        // gauge: mean of a per channel = 0
        const double wg = 1e4;
        for (int c = 0; c < 3; ++c)
            for (int i = 0; i < n; ++i) {
                if (!A.images[i].used) continue;
                for (int j = 0; j < n; ++j) {
                    if (!A.images[j].used) continue;
                    M.at<double>(NS * i + c, NS * j + c) += wg;
                }
            }
        cv::Mat x;
        if (!cv::solve(M, b, x, cv::DECOMP_CHOLESKY)) cv::solve(M, b, x, cv::DECOMP_SVD);
        for (int q = 0; q < U; ++q) sol[q] = x.at<double>(q);
    }
    for (int i = 0; i < n; ++i) {
        auto& im = A.images[i];
        if (!im.used) continue;
        for (int c = 0; c < 3; ++c) im.gainA[c] = sol[NS * i + c];
        for (int q = 0; q < kGainTerms; ++q) im.gainB[q] = sol[NS * i + 3 + q];
    }
    for (int g = 0; g < G; ++g) {
        A.groups[g].vig1 = sol[NS * n + 2 * g];
        A.groups[g].vig2 = sol[NS * n + 2 * g + 1];
    }

    if (!opt.glareRemoval) return;
    // glare: brightness excess relative to the other views of the same spot
    const int GW = 24, GH = 18;
    std::vector<cv::Mat> acc(n), cnt(n);
    for (int i = 0; i < n; ++i) {
        acc[i] = cv::Mat::zeros(GH, GW, CV_32F);
        cnt[i] = cv::Mat::zeros(GH, GW, CV_32F);
    }
    for (auto& p : points) {
        std::vector<double> lc(p.size());
        for (size_t a = 0; a < p.size(); ++a) {
            const auto& s = p[a];
            const auto& im = A.images[s.img];
            const auto& grp = A.groups[im.group];
            cv::Vec3f c;
            for (int ch = 0; ch < 3; ++ch)
                c[ch] = float(s.v[ch] * std::exp(-logGain(im, grp, ch, s.u.x, s.u.y)));
            lc[a] = std::log(std::max(lum(c), 1e-4f));
        }
        std::vector<double> sorted = lc;
        std::sort(sorted.begin(), sorted.end());
        double refv = sorted.size() >= 3 ? sorted[sorted.size() / 2] : sorted[0];
        for (size_t a = 0; a < p.size(); ++a) {
            const auto& s = p[a];
            const auto& im = A.images[s.img];
            double e = lc[a] - refv;
            double thr = sorted.size() >= 3 ? 0.08 : 0.15;
            double ex = std::max(0.0, e - thr);
            int gx = std::clamp(int(s.u.x / im.width * GW), 0, GW - 1);
            int gy = std::clamp(int(s.u.y / im.height * GH), 0, GH - 1);
            acc[s.img].at<float>(gy, gx) += (float)ex;
            cnt[s.img].at<float>(gy, gx) += 1;
        }
    }
    for (int i = 0; i < n; ++i) {
        if (!A.images[i].used) continue;
        cv::Mat g;
        cv::divide(acc[i], cnt[i] + 1e-3, g);
        // saturated highlights were excluded from samples; dilate to cover them
        cv::dilate(g, g, cv::getStructuringElement(cv::MORPH_ELLIPSE, {3, 3}));
        cv::GaussianBlur(g, g, cv::Size(0, 0), 0.8);
        double mx;
        cv::minMaxLoc(g, nullptr, &mx);
        if (mx > 0.02) A.images[i].glare = g;
    }
}

// Estimates the world illumination field from a raw (gain corrected) linear
// preview mosaic. previewOrigin/previewPPU map preview pixels to the plane.
void solveIllumination(Alignment& A, const cv::Mat& lin, const cv::Mat& cov,
                       const cv::Point2d& previewOrigin, double previewPPU, bool flatten) {
    Illumination& I = A.illum;
    I = Illumination();
    cv::Mat L;
    cv::transform(lin, L, cv::Matx13f(0.0722f, 0.7152f, 0.2126f));
    cv::Mat covMask = cov > 0;

    // global white level (99th percentile of covered luminance)
    std::vector<float> vals;
    for (int y = 0; y < L.rows; y += 2)
        for (int x = 0; x < L.cols; x += 2)
            if (covMask.at<uchar>(y, x)) vals.push_back(L.at<float>(y, x));
    if (vals.empty()) return;
    std::sort(vals.begin(), vals.end());
    I.whiteLevel = std::max(1e-3f, vals[size_t(vals.size() * 0.99)]);
    I.blackLevel = vals[size_t(vals.size() * 0.005)] / I.whiteLevel;
    I.paper = cv::Vec3d::all(I.whiteLevel);
    if (!flatten) return;

    const int cellPx = std::max(8, std::max(L.cols, L.rows) / 40);
    const int gc = (L.cols + cellPx - 1) / cellPx, gr = (L.rows + cellPx - 1) / cellPx;
    cv::Mat data(gr, gc, CV_32FC3, cv::Scalar::all(0)), w0(gr, gc, CV_32F, cv::Scalar(0));
    for (int r = 0; r < gr; ++r)
        for (int c = 0; c < gc; ++c) {
            cv::Rect cell(c * cellPx, r * cellPx, std::min(cellPx, L.cols - c * cellPx),
                          std::min(cellPx, L.rows - r * cellPx));
            std::vector<std::pair<float, cv::Vec3f>> px;
            for (int y = cell.y; y < cell.y + cell.height; ++y)
                for (int x = cell.x; x < cell.x + cell.width; ++x)
                    if (covMask.at<uchar>(y, x) && std::isfinite(L.at<float>(y, x)))
                        px.push_back({L.at<float>(y, x), lin.at<cv::Vec3f>(y, x)});
            if (px.size() < cell.area() * 0.6) continue;
            std::sort(px.begin(), px.end(), [](auto& a, auto& b) { return a.first < b.first; });
            size_t k90 = size_t(px.size() * 0.9);
            float p90 = px[k90].first;
            if (p90 <= 1e-4f) continue;
            // mean color of the brightest 15% (excluding the very top 2%: specks/glare)
            cv::Vec3f m(0, 0, 0);
            int cnt = 0;
            for (size_t k = size_t(px.size() * 0.83); k < size_t(px.size() * 0.98); ++k) {
                m += px[k].second;
                ++cnt;
            }
            if (cnt == 0) continue;
            m /= (float)cnt;
            // fraction of pixels close to the bright level = how much paper is visible
            size_t near = 0;
            for (auto& q : px)
                if (q.first > 0.85f * p90) ++near;
            double frac = double(near) / px.size();
            data.at<cv::Vec3f>(r, c) = cv::Vec3f(std::log(std::max(m[0], 1e-4f)),
                                                 std::log(std::max(m[1], 1e-4f)),
                                                 std::log(std::max(m[2], 1e-4f)));
            w0.at<float>(r, c) = (float)std::clamp(frac * 1.5, 0.05, 1.0);
        }

    // paper chromaticity: cells that are mostly paper share the paper's color;
    // shadows keep it (roughly), colored content does not.
    {
        std::vector<std::pair<double, std::pair<double, double>>> cand;  // (lum, (cb, cr))
        for (int r = 0; r < gr; ++r)
            for (int c = 0; c < gc; ++c) {
                if (w0.at<float>(r, c) < 0.5f) continue;
                cv::Vec3f v = data.at<cv::Vec3f>(r, c);
                cand.push_back({v[1], {v[0] - v[1], v[2] - v[1]}});
            }
        if (!cand.empty()) {
            std::sort(cand.begin(), cand.end(), [](auto& a, auto& b) { return a.first > b.first; });
            size_t top = std::max<size_t>(1, cand.size() * 4 / 10);
            std::vector<double> cbs, crs;
            for (size_t k = 0; k < top; ++k) {
                cbs.push_back(cand[k].second.first);
                crs.push_back(cand[k].second.second);
            }
            std::nth_element(cbs.begin(), cbs.begin() + cbs.size() / 2, cbs.end());
            std::nth_element(crs.begin(), crs.begin() + crs.size() / 2, crs.end());
            double pcb = cbs[cbs.size() / 2], pcr = crs[crs.size() / 2];
            for (int r = 0; r < gr; ++r)
                for (int c = 0; c < gc; ++c) {
                    if (w0.at<float>(r, c) <= 0) continue;
                    cv::Vec3f v = data.at<cv::Vec3f>(r, c);
                    double d = std::hypot(v[0] - v[1] - pcb, v[2] - v[1] - pcr);
                    w0.at<float>(r, c) *= (float)std::max(0.02, std::exp(-(d / 0.08) * (d / 0.08)));
                }
        }
    }

    // smooth fit with thin-plate regularization and asymmetric robust weights
    const int U = gr * gc;
    auto solveChannel = [&](const std::vector<double>& d, const std::vector<double>& w,
                            std::vector<double>& f) {
        Sparse M(U);
        std::vector<double> b(U, 0);
        const double lam2 = 1.5, lam1 = 0.01;
        for (int k = 0; k < U; ++k) {
            if (w[k] > 0) {
                M.add(k, k, w[k]);
                b[k] += w[k] * d[k];
            }
        }
        auto addTerm = [&](const int* id, const double* c, int m, double lam) {
            for (int p = 0; p < m; ++p)
                for (int q = 0; q < m; ++q) M.add(id[p], id[q], lam * c[p] * c[q]);
        };
        for (int r = 0; r < gr; ++r)
            for (int c = 0; c < gc; ++c) {
                int k = r * gc + c;
                if (c + 2 < gc) {
                    int id[3] = {k, k + 1, k + 2};
                    double co[3] = {1, -2, 1};
                    addTerm(id, co, 3, lam2);
                }
                if (r + 2 < gr) {
                    int id[3] = {k, k + gc, k + 2 * gc};
                    double co[3] = {1, -2, 1};
                    addTerm(id, co, 3, lam2);
                }
                if (c + 1 < gc && r + 1 < gr) {
                    int id[4] = {k, k + 1, k + gc, k + gc + 1};
                    double co[4] = {1, -1, -1, 1};
                    addTerm(id, co, 4, 2 * lam2);
                }
                if (c + 1 < gc) {
                    int id[2] = {k, k + 1};
                    double co[2] = {1, -1};
                    addTerm(id, co, 2, lam1);
                }
                if (r + 1 < gr) {
                    int id[2] = {k, k + gc};
                    double co[2] = {1, -1};
                    addTerm(id, co, 2, lam1);
                }
            }
        // weak anchor so cells without data stay defined
        double mean = 0, ws = 0;
        for (int k = 0; k < U; ++k) {
            mean += w[k] * d[k];
            ws += w[k];
        }
        mean = ws > 0 ? mean / ws : 0;
        for (int k = 0; k < U; ++k) {
            M.add(k, k, 1e-4);
            b[k] += 1e-4 * mean;
        }
        CSR csr(M);
        cg(csr, b, f);
    };

    std::vector<double> dl(U), w(U), fl;
    for (int k = 0; k < U; ++k) {
        cv::Vec3f v = data.at<cv::Vec3f>(k / gc, k % gc);
        dl[k] = std::log(std::max(1e-6f, lum(cv::Vec3f(std::exp(v[0]), std::exp(v[1]), std::exp(v[2])))));
        w[k] = w0.at<float>(k / gc, k % gc);
    }
    for (int it = 0; it < 8; ++it) {
        solveChannel(dl, w, fl);
        if (getenv("SS_DEBUG")) { double s=0, sd=0, sw=0; int nn=0; for (int k = 0; k < U; ++k) { s += fl[k]; sd += dl[k]; sw += w[k]; nn += std::isnan(dl[k]) + std::isnan(w[k]); } fprintf(stderr, "illum it=%d sumf=%g sumd=%g sumw=%g nan=%d U=%d\n", it, s, sd, sw, nn, U); }
        for (int k = 0; k < U; ++k) {
            double base = w0.at<float>(k / gc, k % gc);
            if (base <= 0) continue;
            double r = dl[k] - fl[k];
            double wk = base;
            if (r < -0.1) wk *= std::exp(-std::pow((r + 0.1) / 0.1, 2));  // much darker: content
            w[k] = wk;
        }
    }
    double support = 0, covered = 0;
    for (int k = 0; k < U; ++k) {
        if (w0.at<float>(k / gc, k % gc) > 0) covered += 1;
        support += w[k];
    }
    if (covered == 0 || support / covered < 0.2) return;  // not enough paper visible

    cv::Mat field(gr, gc, CV_32FC3);
    for (int ch = 0; ch < 3; ++ch) {
        std::vector<double> d(U), f;
        for (int k = 0; k < U; ++k) d[k] = data.at<cv::Vec3f>(k / gc, k % gc)[ch];
        solveChannel(d, w, f);
        if (getenv("SS_DEBUG")) { int nd=0, nf=0; for (int k=0;k<U;++k){nd+=std::isnan(d[k]); nf+=std::isnan(f[k]);} fprintf(stderr,"ch %d nanD=%d nanF=%d f0=%g\n", ch, nd, nf, f.empty()?-1:f[0]); }
        for (int k = 0; k < U; ++k) field.at<cv::Vec3f>(k / gc, k % gc)[ch] = (float)f[k];
    }
    // paper color = weighted median-ish (weighted mean in log) of the field on paper cells
    cv::Vec3d pl(0, 0, 0);
    double ws = 0;
    for (int k = 0; k < U; ++k) {
        if (w[k] < 0.3) continue;
        cv::Vec3f v = field.at<cv::Vec3f>(k / gc, k % gc);
        for (int ch = 0; ch < 3; ++ch) pl[ch] += w[k] * v[ch];
        ws += w[k];
    }
    if (ws <= 0) return;
    for (int ch = 0; ch < 3; ++ch) I.paper[ch] = std::exp(pl[ch] / ws);
    I.logField = field;
    I.cell = cellPx / previewPPU;
    I.gridOrigin = previewOrigin + cv::Point2d((cellPx - 1) * 0.5 / previewPPU, (cellPx - 1) * 0.5 / previewPPU);
    I.valid = true;

    // black level after flattening
    std::vector<float> fl2;
    for (int y = 0; y < L.rows; y += 2)
        for (int x = 0; x < L.cols; x += 2) {
            if (!covMask.at<uchar>(y, x)) continue;
            int r = std::min(y / cellPx, gr - 1), c = std::min(x / cellPx, gc - 1);
            cv::Vec3f fv = field.at<cv::Vec3f>(r, c);
            float fL = lum(cv::Vec3f(std::exp(fv[0]), std::exp(fv[1]), std::exp(fv[2])));
            fl2.push_back(L.at<float>(y, x) / std::max(fL, 1e-5f));
        }
    std::sort(fl2.begin(), fl2.end());
    I.blackLevel = fl2.empty() ? 0 : fl2[size_t(fl2.size() * 0.003)];
}

}  // namespace stitchscan
