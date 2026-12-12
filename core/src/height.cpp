// Relief estimation. After the plane bundle adjustment, matches on non-flat
// paper still disagree by parallax: a point lifted off the plane is seen in
// slightly different plane positions from different camera positions. Two
// rays per match are triangulated to a 3D point and a smooth height field
// Z(X, Y) is fitted to all points (robust, weighted by triangulation
// precision, membrane regularization).
#include <opencv2/core.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "bundle.hpp"
#include "photometric.hpp"
#include "sparse.hpp"

namespace stitchscan {

namespace {

// Closest point between two rays; returns false for (near) parallel rays.
bool triangulate(const cv::Vec3d& Ca, const cv::Vec3d& da, const cv::Vec3d& Cb,
                 const cv::Vec3d& db, cv::Vec3d& P) {
    cv::Vec3d w = Ca - Cb;
    double a = da.dot(da), b = da.dot(db), c = db.dot(db), d = da.dot(w), e = db.dot(w);
    double den = a * c - b * b;
    if (den < 1e-12 * a * c) return false;
    double s = (b * e - c * d) / den, t = (a * e - b * d) / den;
    if (s <= 0 || t <= 0) return false;
    P = 0.5 * ((Ca + s * da) + (Cb + t * db));
    return true;
}

}  // namespace

void solveHeight(Alignment& A, const std::vector<PairMatch>& pairs) {
    A.height = HeightField();
    struct Obs {
        double X, Y, Z, w;
    };
    std::vector<Obs> obs;
    for (const auto& pm : pairs) {
        if (!pm.active) continue;
        const auto &a = A.images[pm.i], &b = A.images[pm.j];
        const Intrinsics &Ka = A.groups[a.group].K, &Kb = A.groups[b.group].K;
        cv::Matx33d Ra = a.R(), Rb = b.R();
        for (size_t k = 0; k < pm.pi.size(); ++k) {
            if (!pm.ba.empty() && !pm.ba[k]) continue;
            cv::Vec3d Ca, da, Cb, db, P, P1;
            pixelRay(Ka, Ra, a.t, pm.pi[k], Ca, da);
            pixelRay(Kb, Rb, b.t, pm.pj[k], Cb, db);
            if (!triangulate(Ca, da, Cb, db, P)) continue;
            // precision: height change for a 1 px error in image b
            pixelRay(Kb, Rb, b.t, pm.pj[k] + cv::Point2d(1, 0), Cb, db);
            double sz = 0;
            if (triangulate(Ca, da, Cb, db, P1)) sz = std::max(sz, std::abs(P1[2] - P[2]));
            pixelRay(Kb, Rb, b.t, pm.pj[k] + cv::Point2d(0, 1), Cb, db);
            if (triangulate(Ca, da, Cb, db, P1)) sz = std::max(sz, std::abs(P1[2] - P[2]));
            if (sz <= 0) continue;
            obs.push_back({P[0], P[1], P[2], 1.0 / (sz * sz)});
        }
    }
    if (obs.size() < 50) return;
    // extent of the observed area (robust: 0.5 / 99.5 percentiles plus margin)
    cv::Rect2d bbox;
    {
        std::vector<double> xs, ys;
        for (auto& o : obs) {
            xs.push_back(o.X);
            ys.push_back(o.Y);
        }
        std::sort(xs.begin(), xs.end());
        std::sort(ys.begin(), ys.end());
        size_t lo = xs.size() / 200, hi = xs.size() - 1 - xs.size() / 200;
        double mx = 0.05 * (xs[hi] - xs[lo]), my = 0.05 * (ys[hi] - ys[lo]);
        bbox = cv::Rect2d(xs[lo] - mx, ys[lo] - my, xs[hi] - xs[lo] + 2 * mx, ys[hi] - ys[lo] + 2 * my);
        if (bbox.width <= 0 || bbox.height <= 0) return;
    }

    // grid
    const double cell = std::max(bbox.width, bbox.height) / 48.0;
    const int cols = std::max(2, (int)std::ceil(bbox.width / cell) + 1);
    const int rows = std::max(2, (int)std::ceil(bbox.height / cell) + 1);
    const int U = rows * cols;
    auto weights = [&](double X, double Y, int* id, double* wt) {
        double gx = std::clamp((X - bbox.x) / cell, 0.0, cols - 1.0);
        double gy = std::clamp((Y - bbox.y) / cell, 0.0, rows - 1.0);
        int x0 = std::min((int)gx, cols - 2), y0 = std::min((int)gy, rows - 2);
        double fx = gx - x0, fy = gy - y0;
        id[0] = y0 * cols + x0;
        id[1] = id[0] + 1;
        id[2] = id[0] + cols;
        id[3] = id[2] + 1;
        wt[0] = (1 - fx) * (1 - fy);
        wt[1] = fx * (1 - fy);
        wt[2] = (1 - fx) * fy;
        wt[3] = fx * fy;
    };

    // normalize weights: median precision -> weight 1 (per observation)
    {
        std::vector<double> ws;
        for (auto& o : obs) ws.push_back(o.w);
        std::nth_element(ws.begin(), ws.begin() + ws.size() / 2, ws.end());
        double med = ws[ws.size() / 2];
        for (auto& o : obs) o.w = std::min(o.w / med, 4.0);
    }
    const double perCell = double(obs.size()) / U;
    const double lamS = std::max(0.5, 0.8 * perCell);  // smoothness relative to data density
    const double lam0 = 1e-3;
    std::vector<double> base(obs.size());
    for (size_t k = 0; k < obs.size(); ++k) base[k] = obs[k].w;
    std::vector<double> z;
    for (int iter = 0; iter < 4; ++iter) {
        Sparse M(U);
        std::vector<double> rhs(U, 0);
        for (const auto& o : obs) {
            int id[4];
            double wt[4];
            weights(o.X, o.Y, id, wt);
            for (int p = 0; p < 4; ++p) {
                for (int q = 0; q < 4; ++q) M.add(id[p], id[q], o.w * wt[p] * wt[q]);
                rhs[id[p]] += o.w * wt[p] * o.Z;
            }
        }
        for (int r = 0; r < rows; ++r)
            for (int c = 0; c < cols; ++c) {
                int id = r * cols + c;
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
        CSR csr(M);
        cg(csr, rhs, z);
        // robust reweighting on normalized residuals
        std::vector<double> res(obs.size());
        for (size_t k = 0; k < obs.size(); ++k) {
            int id[4];
            double wt[4];
            weights(obs[k].X, obs[k].Y, id, wt);
            double v = 0;
            for (int p = 0; p < 4; ++p) v += wt[p] * z[id[p]];
            res[k] = std::abs(v - obs[k].Z) * std::sqrt(base[k]);
        }
        std::vector<double> s = res;
        std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
        double t = 3 * std::max(1e-12, s[s.size() / 2]);
        for (size_t k = 0; k < obs.size(); ++k)
            obs[k].w = base[k] * (res[k] <= t ? 1.0 : t / res[k]);
    }

    A.height.origin = {bbox.x, bbox.y};
    A.height.cell = cell;
    A.height.Z.create(rows, cols, CV_64F);
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < cols; ++c) A.height.Z.at<double>(r, c) = z[r * cols + c];

    if (debugEnabled()) {
        double mn, mx;
        cv::minMaxLoc(A.height.Z, &mn, &mx);
        fprintf(stderr, "relief: %zu points, grid %dx%d, Z range %.5f..%.5f (cell %.5f)\n",
                obs.size(), cols, rows, mn, mx, cell);
    }
}

}  // namespace stitchscan
