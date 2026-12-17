// Local deformation ("deghosting"). Real paper is rarely perfectly flat (folds,
// waves, curl). The plane model then leaves small residual misalignments in
// overlaps that would show as double lines. Each image gets a smooth 2D offset
// field (bilinear grid over the image) so that all overlaps agree.
#include <opencv2/core.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <unordered_map>

#include "bundle.hpp"
#include "sparse.hpp"

namespace stitchscan {

namespace {

// bilinear weights of image point (u,v) on a rows x cols node grid
inline int nodeWeights(double u, double v, int w, int h, int rows, int cols, int* idx,
                       double* wt) {
    double gx = std::clamp(u / (w - 1) * (cols - 1), 0.0, cols - 1.0);
    double gy = std::clamp(v / (h - 1) * (rows - 1), 0.0, rows - 1.0);
    int x0 = std::min((int)gx, cols - 2), y0 = std::min((int)gy, rows - 2);
    double fx = gx - x0, fy = gy - y0;
    idx[0] = y0 * cols + x0;
    wt[0] = (1 - fx) * (1 - fy);
    idx[1] = y0 * cols + x0 + 1;
    wt[1] = fx * (1 - fy);
    idx[2] = (y0 + 1) * cols + x0;
    wt[2] = (1 - fx) * fy;
    idx[3] = (y0 + 1) * cols + x0 + 1;
    wt[3] = fx * fy;
    return 4;
}

}  // namespace

// ppu: pixels per plane unit used to express the energy in pixels.
void solveMesh(Alignment& A, const std::vector<PairMatch>& pairs, int rows, int cols,
               double ppu) {
    const int n = (int)A.images.size();
    std::vector<int> base(n, -1);
    int U = 0;
    for (int i = 0; i < n; ++i)
        if (A.images[i].used) {
            base[i] = U;
            U += rows * cols;
        }
    if (U == 0) return;

    struct Obs {
        int i, j;
        cv::Point2d ui, uj;
        double ex, ey;  // target (X_j - X_i) * ppu
        double w;
    };
    std::vector<Obs> obs;
    for (const auto& pm : pairs) {
        if (!pm.active) continue;
        const auto &a = A.images[pm.i], &b = A.images[pm.j];
        cv::Matx33d Ra = a.R(), Rb = b.R();
        for (size_t k = 0; k < pm.pi.size(); ++k) {
            cv::Point2d Xa, Xb;
            if (!backprojectSurface(A.groups[a.group].K, Ra, a.t, A.height, pm.pi[k], Xa)) continue;
            if (!backprojectSurface(A.groups[b.group].K, Rb, b.t, A.height, pm.pj[k], Xb)) continue;
            obs.push_back({pm.i, pm.j, pm.pi[k], pm.pj[k], (Xb.x - Xa.x) * ppu,
                           (Xb.y - Xa.y) * ppu, 1.0});
        }
    }
    if (obs.empty()) return;

    const double lamS = 4.0, lam0 = 0.02;
    std::vector<double> sx, sy;
    for (int iter = 0; iter < 3; ++iter) {
        Sparse M(U);
        std::vector<double> bx(U, 0), by(U, 0);
        for (const auto& o : obs) {
            const auto &a = A.images[o.i], &b = A.images[o.j];
            int ia[4], ib[4];
            double wa[4], wb[4];
            nodeWeights(o.ui.x, o.ui.y, a.width, a.height, rows, cols, ia, wa);
            nodeWeights(o.uj.x, o.uj.y, b.width, b.height, rows, cols, ib, wb);
            // residual: sum wa*Da - sum wb*Db - e
            int id[8];
            double c[8];
            for (int k = 0; k < 4; ++k) {
                id[k] = base[o.i] + ia[k];
                c[k] = wa[k];
                id[4 + k] = base[o.j] + ib[k];
                c[4 + k] = -wb[k];
            }
            for (int p = 0; p < 8; ++p) {
                for (int q = 0; q < 8; ++q) M.add(id[p], id[q], o.w * c[p] * c[q]);
                bx[id[p]] += o.w * c[p] * o.ex;
                by[id[p]] += o.w * c[p] * o.ey;
            }
        }
        for (int i = 0; i < n; ++i) {
            if (base[i] < 0) continue;
            for (int r = 0; r < rows; ++r)
                for (int c = 0; c < cols; ++c) {
                    int id = base[i] + r * cols + c;
                    M.add(id, id, lam0);
                    auto link = [&](int id2) {
                        M.add(id, id, lamS);
                        M.add(id2, id2, lamS);
                        M.add(id, id2, -lamS);
                        M.add(id2, id, -lamS);
                    };
                    if (c + 1 < cols) link(id + 1);
                    if (r + 1 < rows) link(id + cols);
                }
        }
        CSR csr(M);
        cg(csr, bx, sx);
        cg(csr, by, sy);

        // robust reweighting
        std::vector<double> res(obs.size());
        for (size_t k = 0; k < obs.size(); ++k) {
            const auto& o = obs[k];
            const auto &a = A.images[o.i], &b = A.images[o.j];
            int ia[4], ib[4];
            double wa[4], wb[4];
            nodeWeights(o.ui.x, o.ui.y, a.width, a.height, rows, cols, ia, wa);
            nodeWeights(o.uj.x, o.uj.y, b.width, b.height, rows, cols, ib, wb);
            double rx = -o.ex, ry = -o.ey;
            for (int q = 0; q < 4; ++q) {
                rx += wa[q] * sx[base[o.i] + ia[q]] - wb[q] * sx[base[o.j] + ib[q]];
                ry += wa[q] * sy[base[o.i] + ia[q]] - wb[q] * sy[base[o.j] + ib[q]];
            }
            res[k] = std::hypot(rx, ry);
        }
        std::vector<double> s = res;
        std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
        double med = std::max(0.5, s[s.size() / 2]);
        if (debugEnabled()) {
            int n3 = 0, n6 = 0;
            for (double r : res) { n3 += r > 3; n6 += r > 6; }
            fprintf(stderr, "mesh iter %d: obs %zu median %.2f px, >3px %.1f%%, >6px %.1f%%\n", iter,
                    obs.size(), med, 100.0 * n3 / res.size(), 100.0 * n6 / res.size());
            if (iter == 2) {
                std::map<std::pair<int, int>, std::pair<int, int>> pc;
                for (size_t k = 0; k < obs.size(); ++k) {
                    auto& e = pc[{obs[k].i, obs[k].j}];
                    e.second++;
                    if (res[k] > 6) e.first++;
                }
                std::vector<std::pair<int, std::pair<int, int>>> v;
                for (auto& kv : pc) v.push_back({kv.second.first, kv.first});
                std::sort(v.rbegin(), v.rend());
                for (size_t q = 0; q < std::min<size_t>(12, v.size()); ++q)
                    fprintf(stderr, "  pair %d-%d: %d of %d > 6px\n", v[q].second.first, v[q].second.second,
                            v[q].first, pc[v[q].second].second);
            }
        }
        for (size_t k = 0; k < obs.size(); ++k) {
            // real local bends leave residuals of several pixels: only clearly
            // wrong matches may be discounted, or exactly the spots that need
            // deghosting get ignored
            double t = std::max(3 * med, 8.0);
            obs[k].w = res[k] <= t ? 1.0 : t / res[k];
        }
    }

    for (int i = 0; i < n; ++i) {
        ImageModel& im = A.images[i];
        if (base[i] < 0) {
            im.meshX.release();
            im.meshY.release();
            continue;
        }
        im.meshX.create(rows, cols, CV_64F);
        im.meshY.create(rows, cols, CV_64F);
        for (int r = 0; r < rows; ++r)
            for (int c = 0; c < cols; ++c) {
                im.meshX.at<double>(r, c) = sx[base[i] + r * cols + c] / ppu;
                im.meshY.at<double>(r, c) = sy[base[i] + r * cols + c] / ppu;
            }
    }
}

}  // namespace stitchscan
