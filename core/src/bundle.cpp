#include "bundle.hpp"
#include "photometric.hpp"

#include <opencv2/calib3d.hpp>

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <map>
#include <numeric>
#include <queue>

namespace stitchscan {

namespace {

// pixel in a -> point on the paper surface -> pixel in b
inline bool transfer(const Intrinsics& Ka, const cv::Matx33d& Ra, const cv::Vec3d& ta,
                     const Intrinsics& Kb, const cv::Matx33d& Rb, const cv::Vec3d& tb,
                     const cv::Point2d& pa, cv::Point2d& pb, const HeightField& hf) {
    cv::Point2d X;
    if (!hf.valid()) {
        if (!backprojectPt(Ka, Ra, ta, pa, X)) return false;
        return projectPt(Kb, Rb, tb, X.x, X.y, pb);
    }
    if (!backprojectSurface(Ka, Ra, ta, hf, pa, X)) return false;
    return projectPt3(Kb, Rb, tb, X.x, X.y, hf.at(X.x, X.y), pb);
}

constexpr double kBadResidual = 200.0;

struct CamState {
    cv::Vec3d r, t;
    cv::Matx33d R;
    cv::Matx33d Rp[3];  // R for r + eps * e_k
};

}  // namespace

double matchError(const Alignment& A, const PairMatch& pm, size_t k, bool withMesh) {
    const ImageModel& a = A.images[pm.i];
    const ImageModel& b = A.images[pm.j];
    const Intrinsics& Ka = A.groups[a.group].K;
    const Intrinsics& Kb = A.groups[b.group].K;
    cv::Matx33d Ra = a.R(), Rb = b.R();
    cv::Point2d Xa, Xb;
    const HeightField none;
    const HeightField& hf = withMesh ? A.height : none;
    if (!backprojectSurface(Ka, Ra, a.t, hf, pm.pi[k], Xa) ||
        !backprojectSurface(Kb, Rb, b.t, hf, pm.pj[k], Xb))
        return kBadResidual;
    if (withMesh) {
        // content seen at Xa in image a is rendered at Xa + D_a(u_a)
        if (!a.meshX.empty()) {
            Xa.x += sampleGrid<double>(a.meshX, pm.pi[k].x, pm.pi[k].y, a.width, a.height);
            Xa.y += sampleGrid<double>(a.meshY, pm.pi[k].x, pm.pi[k].y, a.width, a.height);
        }
        if (!b.meshX.empty()) {
            Xb.x += sampleGrid<double>(b.meshX, pm.pj[k].x, pm.pj[k].y, b.width, b.height);
            Xb.y += sampleGrid<double>(b.meshY, pm.pj[k].x, pm.pj[k].y, b.width, b.height);
        }
    }
    // express the plane discrepancy in pixels of image b
    cv::Point2d p1, p2;
    double Za = hf.at(Xa.x, Xa.y), Zb = hf.at(Xb.x, Xb.y);
    if (!projectPt3(Kb, Rb, b.t, Xa.x, Xa.y, Za, p1) || !projectPt3(Kb, Rb, b.t, Xb.x, Xb.y, Zb, p2))
        return kBadResidual;
    return std::hypot(p1.x - p2.x, p1.y - p2.y);
}

static void decomposeInit(const Intrinsics& Kr, const Intrinsics& Ki, const cv::Matx33d& Hir,
                          cv::Vec3d& rvec, cv::Vec3d& t) {
    // plane point X maps to reference pixel via Kr * (X, Y, 1)
    cv::Matx33d Kmr(Kr.f, 0, Kr.cx, 0, Kr.f, Kr.cy, 0, 0, 1);
    cv::Matx33d Kmi_inv(1 / Ki.f, 0, -Ki.cx / Ki.f, 0, 1 / Ki.f, -Ki.cy / Ki.f, 0, 0, 1);
    cv::Matx33d M = Kmi_inv * Hir * Kmr;
    cv::Vec3d m1(M(0, 0), M(1, 0), M(2, 0)), m2(M(0, 1), M(1, 1), M(2, 1)),
        m3(M(0, 2), M(1, 2), M(2, 2));
    double lam = 0.5 * (cv::norm(m1) + cv::norm(m2));
    if (m3[2] < 0) lam = -lam;
    cv::Vec3d r1 = m1 / lam, r2 = m2 / lam;
    t = m3 / lam;
    cv::Vec3d r3 = r1.cross(r2);
    cv::Matx33d Rq(r1[0], r2[0], r3[0], r1[1], r2[1], r3[1], r1[2], r2[2], r3[2]);
    cv::SVD svd(cv::Mat(Rq), cv::SVD::FULL_UV);
    cv::Mat Rm = svd.u * svd.vt;
    if (cv::determinant(Rm) < 0) {
        cv::Mat u = svd.u.clone();
        u.col(2) *= -1;
        Rm = u * svd.vt;
    }
    rvec = rotToVec(cv::Matx33d(Rm));
}

bool solveGeometry(Alignment& A, const std::vector<InputImage>& inputs,
                   const std::vector<RegImage>& regs, std::vector<PairMatch>& pairs,
                   const AnalyzeOptions& opt, AnalyzeResult& res, const ProgressFn& progress,
                   double p0, double p1) {
    const int n = (int)regs.size();

    // ---- camera groups
    A.groups.clear();
    A.images.assign(n, ImageModel());
    std::map<std::tuple<int, int, long>, int> gmap;
    for (int i = 0; i < n; ++i) {
        ImageModel& im = A.images[i];
        im.path = inputs[i].path;
        im.width = regs[i].width;
        im.height = regs[i].height;
        im.used = regs[i].ok;
        double diag = std::hypot(im.width, im.height);
        double f0 = inputs[i].focalPx > 0   ? inputs[i].focalPx
                    : inputs[i].focal35 > 0 ? inputs[i].focal35 / 43.2666 * diag
                                            : 26.0 / 43.2666 * diag;
        auto key = std::make_tuple(im.width, im.height, std::lround(f0 / 2));
        auto it = gmap.find(key);
        if (it == gmap.end()) {
            CameraGroup g;
            g.width = im.width;
            g.height = im.height;
            g.K.f = f0;
            g.f0 = f0;
            g.K.cx = (im.width - 1) * 0.5;
            g.K.cy = (im.height - 1) * 0.5;
            it = gmap.emplace(key, (int)A.groups.size()).first;
            A.groups.push_back(g);
        }
        im.group = it->second;
    }

    // ---- connectivity, reference and spanning tree (max inliers)
    std::vector<std::vector<int>> adj(n);
    for (int p = 0; p < (int)pairs.size(); ++p) {
        adj[pairs[p].i].push_back(p);
        adj[pairs[p].j].push_back(p);
    }
    std::vector<int> comp(n, -1);
    int ncomp = 0, bestComp = -1, bestSize = 0;
    for (int s = 0; s < n; ++s) {
        if (comp[s] >= 0 || !regs[s].ok) continue;
        int size = 0;
        std::vector<int> st = {s};
        comp[s] = ncomp;
        while (!st.empty()) {
            int u = st.back();
            st.pop_back();
            ++size;
            for (int p : adj[u]) {
                int v = pairs[p].i == u ? pairs[p].j : pairs[p].i;
                if (comp[v] < 0) {
                    comp[v] = ncomp;
                    st.push_back(v);
                }
            }
        }
        if (size > bestSize) {
            bestSize = size;
            bestComp = ncomp;
        }
        ++ncomp;
    }
    if (bestSize < 2) {
        res.error = "The photos do not overlap enough to be stitched (no matching pair found).";
        return false;
    }
    for (int i = 0; i < n; ++i) {
        if (comp[i] != bestComp) {
            if (A.images[i].used)
                A.warnings.push_back("Photo " + std::to_string(i + 1) +
                                     " could not be connected to the others and was skipped.");
            A.images[i].used = false;
        }
    }
    int ref = -1;
    long bestW = -1;
    for (int i = 0; i < n; ++i) {
        if (!A.images[i].used) continue;
        long w = 0;
        for (int p : adj[i]) w += pairs[p].inliers;
        if (w > bestW) {
            bestW = w;
            ref = i;
        }
    }

    std::vector<cv::Matx33d> Hfromref(n, cv::Matx33d::eye());
    std::vector<bool> inTree(n, false);
    using QE = std::pair<int, int>;  // (inliers, pair)
    std::priority_queue<QE> pq;
    inTree[ref] = true;
    for (int p : adj[ref]) pq.push({pairs[p].inliers, p});
    while (!pq.empty()) {
        int p = pq.top().second;
        pq.pop();
        const PairMatch& pm = pairs[p];
        int u, v;
        if (inTree[pm.i] && !inTree[pm.j]) {
            u = pm.i;
            v = pm.j;
        } else if (inTree[pm.j] && !inTree[pm.i]) {
            u = pm.j;
            v = pm.i;
        } else {
            continue;
        }
        cv::Matx33d Hvu = (pm.i == u) ? pm.H : pm.H.inv();  // maps u -> v
        Hfromref[v] = Hvu * Hfromref[u];
        inTree[v] = true;
        for (int q : adj[v]) pq.push({pairs[q].inliers, q});
    }

    // ---- initial poses
    const Intrinsics& Kr = A.groups[A.images[ref].group].K;
    for (int i = 0; i < n; ++i) {
        ImageModel& im = A.images[i];
        if (!im.used) continue;
        if (i == ref) {
            im.rvec = cv::Vec3d(0, 0, 0);
            im.t = cv::Vec3d(0, 0, 1);
        } else {
            decomposeInit(Kr, A.groups[im.group].K, Hfromref[i], im.rvec, im.t);
        }
    }
    for (auto& pm : pairs) {
        pm.active = A.images[pm.i].used && A.images[pm.j].used;
        pm.ba.assign(pm.pi.size(), 1);
    }

    // ---- parameter layout
    std::vector<int> camIdx(n, -1);
    int P = 0;
    for (int i = 0; i < n; ++i)
        if (A.images[i].used) {
            camIdx[i] = P;
            P += 6;
        }
    const int G = (int)A.groups.size();
    std::vector<int> grpIdx(G);
    for (int g = 0; g < G; ++g) {
        grpIdx[g] = P;
        P += 3;
    }
    // fixed parameters: reference translation (scale + position gauge) and
    // reference roll (in-plane rotation gauge)
    std::vector<char> fixed(P, 0);
    fixed[camIdx[ref] + 2] = 1;
    for (int k = 3; k < 6; ++k) fixed[camIdx[ref] + k] = 1;
    for (int g = 0; g < G; ++g) {
        if (!opt.estimateFocal) fixed[grpIdx[g]] = 1;
        if (!opt.estimateDistortion) fixed[grpIdx[g] + 1] = fixed[grpIdx[g] + 2] = 1;
    }

    auto getParams = [&]() {
        std::vector<double> x(P, 0);
        for (int i = 0; i < n; ++i)
            if (camIdx[i] >= 0)
                for (int k = 0; k < 3; ++k) {
                    x[camIdx[i] + k] = A.images[i].rvec[k];
                    x[camIdx[i] + 3 + k] = A.images[i].t[k];
                }
        for (int g = 0; g < G; ++g) {
            x[grpIdx[g]] = A.groups[g].K.f;
            x[grpIdx[g] + 1] = A.groups[g].K.k1;
            x[grpIdx[g] + 2] = A.groups[g].K.k2;
        }
        return x;
    };
    auto setParams = [&](const std::vector<double>& x) {
        for (int i = 0; i < n; ++i)
            if (camIdx[i] >= 0)
                for (int k = 0; k < 3; ++k) {
                    A.images[i].rvec[k] = x[camIdx[i] + k];
                    A.images[i].t[k] = x[camIdx[i] + 3 + k];
                }
        for (int g = 0; g < G; ++g) {
            A.groups[g].K.f = x[grpIdx[g]];
            A.groups[g].K.k1 = x[grpIdx[g] + 1];
            A.groups[g].K.k2 = x[grpIdx[g] + 2];
        }
    };

    const double huber = 2.0;
    // Priors: a flat scene barely constrains focal length and distortion
    // (focal/distance ambiguity), so non-flat paper would otherwise drag them
    // anywhere. The prior is scaled with the number of matches so it keeps its
    // strength: a deviation of sigF costs about 1 px^2 per match.
    const double sigF = 0.04, sigK = 0.1;
    auto priorWeight = [&]() {
        double m = 0;
        for (const auto& pm : pairs)
            if (pm.active)
                for (char b : pm.ba) m += b;
        return std::max(m, 50.0);
    };
    double pw = priorWeight();
    const double epsR = 1e-7, epsT = 1e-7;

    // cost with current params; also returns per-pair stats if requested
    auto totalCost = [&]() {
        double c = 0;
        std::vector<cv::Matx33d> Rs(n);
        for (int i = 0; i < n; ++i)
            if (A.images[i].used) Rs[i] = A.images[i].R();
        for (const auto& pm : pairs) {
            if (!pm.active) continue;
            const auto &a = A.images[pm.i], &b = A.images[pm.j];
            const Intrinsics &Ka = A.groups[a.group].K, &Kb = A.groups[b.group].K;
            for (size_t k = 0; k < pm.pi.size(); ++k) {
                if (!pm.ba[k]) continue;
                cv::Point2d q;
                for (int dir = 0; dir < 2; ++dir) {
                    bool ok = dir == 0 ? transfer(Ka, Rs[pm.i], a.t, Kb, Rs[pm.j], b.t, pm.pi[k], q, A.height)
                                       : transfer(Kb, Rs[pm.j], b.t, Ka, Rs[pm.i], a.t, pm.pj[k], q, A.height);
                    const cv::Point2d& tgt = dir == 0 ? pm.pj[k] : pm.pi[k];
                    double e = ok ? std::hypot(q.x - tgt.x, q.y - tgt.y) : kBadResidual;
                    c += e <= huber ? e * e : 2 * huber * e - huber * huber;
                }
            }
        }
        for (int g = 0; g < G; ++g) {
            const auto& gr = A.groups[g];
            double rf = (gr.K.f - gr.f0) / (sigF * gr.f0);
            c += pw * (rf * rf + (gr.K.k1 / sigK) * (gr.K.k1 / sigK) +
                       (gr.K.k2 / sigK) * (gr.K.k2 / sigK));
        }
        return c;
    };

    auto runLM = [&](int maxIter, double pa, double pb) -> bool {
        pw = priorWeight();
        std::vector<double> x = getParams();
        double cost = totalCost();
        double lambda = 1e-3;
        for (int it = 0; it < maxIter; ++it) {
            if (progress && !progress(pa + (pb - pa) * it / maxIter, "Optimizing geometry"))
                return false;
            cv::Mat JtJ = cv::Mat::zeros(P, P, CV_64F), Jtr = cv::Mat::zeros(P, 1, CV_64F);
            std::vector<CamState> cs(n);
            for (int i = 0; i < n; ++i) {
                if (!A.images[i].used) continue;
                cs[i].r = A.images[i].rvec;
                cs[i].t = A.images[i].t;
                cs[i].R = rodrigues(cs[i].r);
                for (int k = 0; k < 3; ++k) {
                    cv::Vec3d r = cs[i].r;
                    r[k] += epsR;
                    cs[i].Rp[k] = rodrigues(r);
                }
            }
            for (const auto& pm : pairs) {
                if (!pm.active) continue;
                const int i = pm.i, j = pm.j;
                const int gi = A.images[i].group, gj = A.images[j].group;
                // involved parameters
                int idx[18];
                int np = 0;
                for (int k = 0; k < 6; ++k) idx[np++] = camIdx[i] + k;
                for (int k = 0; k < 6; ++k) idx[np++] = camIdx[j] + k;
                for (int k = 0; k < 3; ++k) idx[np++] = grpIdx[gi] + k;
                if (gj != gi)
                    for (int k = 0; k < 3; ++k) idx[np++] = grpIdx[gj] + k;

                for (size_t m = 0; m < pm.pi.size(); ++m) {
                    if (!pm.ba[m]) continue;
                    // evaluator for a given perturbation (param slot s, -1 = none)
                    auto eval = [&](int s, double* out) {
                        Intrinsics Ka = A.groups[gi].K, Kb = A.groups[gj].K;
                        cv::Matx33d Ra = cs[i].R, Rb = cs[j].R;
                        cv::Vec3d ta = cs[i].t, tb = cs[j].t;
                        if (s >= 0) {
                            if (s < 3) Ra = cs[i].Rp[s];
                            else if (s < 6) ta[s - 3] += epsT;
                            else if (s < 9) Rb = cs[j].Rp[s - 6];
                            else if (s < 12) tb[s - 9] += epsT;
                            else {
                                int gk = s < 15 ? s - 12 : s - 15;
                                bool first = s < 15;
                                Intrinsics* Kt[2] = {nullptr, nullptr};
                                if (first) {
                                    Kt[0] = &Ka;
                                    if (gj == gi) Kt[1] = &Kb;
                                } else {
                                    Kt[0] = &Kb;
                                }
                                for (auto* K : Kt) {
                                    if (!K) continue;
                                    if (gk == 0) K->f += 1e-6 * K->f;
                                    else if (gk == 1) K->k1 += 1e-7;
                                    else K->k2 += 1e-7;
                                }
                            }
                        }
                        cv::Point2d q;
                        bool ok1 = transfer(Ka, Ra, ta, Kb, Rb, tb, pm.pi[m], q, A.height);
                        out[0] = ok1 ? q.x - pm.pj[m].x : 0;
                        out[1] = ok1 ? q.y - pm.pj[m].y : 0;
                        bool ok2 = transfer(Kb, Rb, tb, Ka, Ra, ta, pm.pj[m], q, A.height);
                        out[2] = ok2 ? q.x - pm.pi[m].x : 0;
                        out[3] = ok2 ? q.y - pm.pi[m].y : 0;
                        return ok1 && ok2;
                    };
                    double r0[4];
                    if (!eval(-1, r0)) continue;
                    double J[4][18];
                    for (int s = 0; s < np; ++s) {
                        double r1[4];
                        eval(s, r1);
                        double h;
                        if (s < 12) h = (s % 6) < 3 ? epsR : epsT;
                        else {
                            int gk = (s - 12) % 3;
                            const Intrinsics& K = s < 15 ? A.groups[gi].K : A.groups[gj].K;
                            h = gk == 0 ? 1e-6 * K.f : 1e-7;
                        }
                        for (int c = 0; c < 4; ++c) J[c][s] = (r1[c] - r0[c]) / h;
                    }
                    // Huber weights per direction
                    double w[2];
                    for (int d = 0; d < 2; ++d) {
                        double e = std::hypot(r0[2 * d], r0[2 * d + 1]);
                        w[d] = e <= huber ? 1.0 : huber / e;
                    }
                    for (int a = 0; a < np; ++a) {
                        if (fixed[idx[a]]) continue;
                        double* jr = Jtr.ptr<double>(idx[a]);
                        for (int c = 0; c < 4; ++c) *jr += w[c / 2] * J[c][a] * r0[c];
                        for (int b = a; b < np; ++b) {
                            if (fixed[idx[b]]) continue;
                            double s = 0;
                            for (int c = 0; c < 4; ++c) s += w[c / 2] * J[c][a] * J[c][b];
                            JtJ.at<double>(idx[a], idx[b]) += s;
                            if (idx[a] != idx[b]) JtJ.at<double>(idx[b], idx[a]) += s;
                        }
                    }
                }
            }
            // priors
            for (int g = 0; g < G; ++g) {
                const auto& gr = A.groups[g];
                int fi = grpIdx[g];
                if (!fixed[fi]) {
                    double s = pw / ((sigF * gr.f0) * (sigF * gr.f0));
                    JtJ.at<double>(fi, fi) += s;
                    Jtr.at<double>(fi) += s * (gr.K.f - gr.f0);
                }
                for (int k = 1; k < 3; ++k)
                    if (!fixed[fi + k]) {
                        double s = pw / (sigK * sigK);
                        JtJ.at<double>(fi + k, fi + k) += s;
                        Jtr.at<double>(fi + k) += s * (k == 1 ? gr.K.k1 : gr.K.k2);
                    }
            }
            for (int p = 0; p < P; ++p)
                if (fixed[p]) JtJ.at<double>(p, p) = 1;

            bool improved = false;
            for (int tries = 0; tries < 8 && !improved; ++tries) {
                cv::Mat Aug = JtJ.clone();
                for (int p = 0; p < P; ++p)
                    Aug.at<double>(p, p) += lambda * std::max(JtJ.at<double>(p, p), 1e-9);
                cv::Mat delta;
                if (!cv::solve(Aug, -Jtr, delta, cv::DECOMP_CHOLESKY)) {
                    lambda *= 10;
                    continue;
                }
                std::vector<double> xn = x;
                for (int p = 0; p < P; ++p)
                    if (!fixed[p]) xn[p] += delta.at<double>(p);
                setParams(xn);
                double nc = totalCost();
                if (nc < cost) {
                    double rel = (cost - nc) / cost;
                    x = xn;
                    cost = nc;
                    lambda = std::max(lambda * 0.3, 1e-9);
                    improved = true;
                    if (rel < 1e-7) return true;
                } else {
                    setParams(x);
                    lambda *= 10;
                }
            }
            if (!improved) break;
        }
        return true;
    };

    // ---- rounds: optimize, drop bad matches and inconsistent pairs, repeat.
    // With relief estimation, the paper shape is re-estimated between passes
    // and the cameras are refined against the curved surface (otherwise the
    // plane fit bends the whole mosaic to absorb the parallax of waves).
    A.height = HeightField();
    const int passes = opt.estimateRelief ? 3 : 1;
    double span = (p1 - p0) / passes;
    for (int pass = 0; pass < passes; ++pass) {
    const bool surf = pass > 0;
    if (surf) solveHeight(A, pairs);
    const double q0 = p0 + span * pass;
    for (int round = 0; round < 3; ++round) {
        if (!runLM(round == 0 ? 60 : 30, q0 + span * round / 3.0, q0 + span * (round + 1) / 3.0))
            return false;
        std::vector<double> all;
        for (auto& pm : pairs)
            if (pm.active)
                for (size_t k = 0; k < pm.pi.size(); ++k)
                    if (pm.ba[k]) all.push_back(matchError(A, pm, k, surf));
        if (all.empty()) break;
        std::nth_element(all.begin(), all.begin() + all.size() / 2, all.end());
        double med = all[all.size() / 2];
        double thr = std::max(8.0, 5 * med);
        bool changed = false;
        for (auto& pm : pairs) {
            if (!pm.active) continue;
            std::vector<double> e(pm.pi.size());
            for (size_t k = 0; k < e.size(); ++k) e[k] = matchError(A, pm, k, surf);
            std::vector<double> s = e;
            std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
            double pmed = s.empty() ? 1e9 : s[s.size() / 2];
            double diag = std::hypot(A.images[pm.i].width, A.images[pm.i].height);
            if (pmed > std::max(0.012 * diag, 8 * med)) {
                pm.active = false;  // inconsistent pair (likely a false match)
                changed = true;
                continue;
            }
            int nb = 0;
            for (size_t k = 0; k < e.size(); ++k) {
                char b = e[k] <= thr;
                if (b != pm.ba[k]) changed = true;
                pm.ba[k] = b;
                nb += b;
            }
            if (nb < 8) {
                pm.active = false;
                changed = true;
            }
        }
        if (!changed) break;
    }
        // Outlier rejection can split the graph: photos that only remain
        // connected to each other have no link to the paper's frame and float
        // freely. Keep the largest connected component and drop photos with
        // implausible poses.
        {
            std::vector<int> cid(n, -1);
            int best = -1, bestN = 0;
            for (int s0 = 0; s0 < n; ++s0) {
                if (!A.images[s0].used || cid[s0] >= 0) continue;
                std::vector<int> st{s0};
                cid[s0] = s0;
                int cnt = 0;
                while (!st.empty()) {
                    int u = st.back();
                    st.pop_back();
                    ++cnt;
                    for (const auto& pm : pairs) {
                        if (!pm.active) continue;
                        int v = pm.i == u ? pm.j : pm.j == u ? pm.i : -1;
                        if (v >= 0 && A.images[v].used && cid[v] < 0) {
                            cid[v] = s0;
                            st.push_back(v);
                        }
                    }
                }
                if (cnt > bestN || (cnt == bestN && cid[ref] == s0)) {
                    bestN = cnt;
                    best = s0;
                }
            }
            std::vector<double> hs;
            for (int i = 0; i < n; ++i)
                if (A.images[i].used && cid[i] == best) {
                    cv::Matx33d R = A.images[i].R();
                    hs.push_back((R.t() * A.images[i].t)[2]);  // camera height above the plane
                }
            std::nth_element(hs.begin(), hs.begin() + hs.size() / 2, hs.end());
            const double hMed = hs.empty() ? 1 : hs[hs.size() / 2];
            for (int i = 0; i < n; ++i) {
                if (!A.images[i].used) continue;
                cv::Matx33d R = A.images[i].R();
                double h = (R.t() * A.images[i].t)[2];
                double tilt = std::acos(std::min(1.0, std::abs(R(2, 2)))) * 180 / CV_PI;
                bool bad = cid[i] != best || tilt > 50 || h < 0.35 * hMed || h > 3 * hMed || R(2, 2) < 0;
                if (!bad) continue;
                A.images[i].used = false;
                for (auto& pm : pairs)
                    if (pm.i == i || pm.j == i) pm.active = false;
                A.warnings.push_back("Photo " + std::to_string(i + 1) +
                                     " did not fit consistently and was skipped.");
            }
        }
        if (debugEnabled()) {
            for (int i = 0; i < n; ++i) {
                if (!A.images[i].used) continue;
                int nm = 0;
                for (auto& pm : pairs)
                    if (pm.active && (pm.i == i || pm.j == i))
                        for (char b : pm.ba) nm += b;
                cv::Matx33d R = A.images[i].R();
                cv::Vec3d C = -(R.t() * A.images[i].t);
                double tilt = std::acos(std::min(1.0, std::abs(R(2, 2)))) * 180 / CV_PI;
                fprintf(stderr, "pass %d img %d matches %d tilt %.1f height %.3f\n", pass, i, nm, tilt, -C[2]);
            }
        }
    }
    if (opt.estimateRelief) solveHeight(A, pairs);

    // images that lost all pairs
    std::vector<int> deg(n, 0);
    for (auto& pm : pairs)
        if (pm.active) {
            deg[pm.i]++;
            deg[pm.j]++;
        }
    for (int i = 0; i < n; ++i)
        if (A.images[i].used && deg[i] == 0) {
            A.images[i].used = false;
            A.warnings.push_back("Photo " + std::to_string(i + 1) +
                                 " did not fit consistently and was skipped.");
        }

    double ss = 0;
    long cnt = 0;
    for (auto& pm : pairs)
        if (pm.active)
            for (size_t k = 0; k < pm.pi.size(); ++k) {
                if (!pm.ba[k]) continue;
                double e = matchError(A, pm, k, true);
                ss += e * e;
                ++cnt;
            }
    res.rmsReprojPx = cnt ? std::sqrt(ss / cnt) : 0;
    int g0 = A.images[ref].group;
    res.focalPx = A.groups[g0].K.f;
    res.k1 = A.groups[g0].K.k1;
    res.k2 = A.groups[g0].K.k2;
    res.imagesUsed = 0;
    for (auto& im : A.images) res.imagesUsed += im.used;
    return true;
}

}  // namespace stitchscan
