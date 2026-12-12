// Minimal sparse symmetric system + Jacobi preconditioned conjugate gradient.
#pragma once

#include <unordered_map>
#include <vector>

namespace stitchscan {

struct Sparse {
    int n;
    std::vector<std::unordered_map<int, double>> rows;
    explicit Sparse(int n_) : n(n_), rows(n_) {}
    void add(int r, int c, double v) { rows[r][c] += v; }
};

struct CSR {
    std::vector<int> ptr, col;
    std::vector<double> val, diag;
    explicit CSR(const Sparse& s) {
        ptr.push_back(0);
        diag.assign(s.n, 0);
        for (int r = 0; r < s.n; ++r) {
            for (auto& [c, v] : s.rows[r]) {
                col.push_back(c);
                val.push_back(v);
                if (c == r) diag[r] = v;
            }
            ptr.push_back((int)col.size());
        }
    }
    void mul(const std::vector<double>& x, std::vector<double>& y) const {
        int n = (int)ptr.size() - 1;
        y.assign(n, 0);
        for (int r = 0; r < n; ++r) {
            double s = 0;
            for (int k = ptr[r]; k < ptr[r + 1]; ++k) s += val[k] * x[col[k]];
            y[r] = s;
        }
    }
};

inline void cg(const CSR& A, const std::vector<double>& b, std::vector<double>& x) {
    int n = (int)b.size();
    x.assign(n, 0);
    std::vector<double> r = b, z(n), p(n), Ap;
    auto prec = [&](const std::vector<double>& in, std::vector<double>& out) {
        for (int i = 0; i < n; ++i) out[i] = A.diag[i] > 0 ? in[i] / A.diag[i] : in[i];
    };
    prec(r, z);
    p = z;
    double rz = 0, bn = 0;
    for (int i = 0; i < n; ++i) {
        rz += r[i] * z[i];
        bn += b[i] * b[i];
    }
    if (bn == 0) return;
    for (int it = 0; it < 3000; ++it) {
        A.mul(p, Ap);
        double pAp = 0;
        for (int i = 0; i < n; ++i) pAp += p[i] * Ap[i];
        if (pAp <= 0) break;
        double a = rz / pAp, rn = 0;
        for (int i = 0; i < n; ++i) {
            x[i] += a * p[i];
            r[i] -= a * Ap[i];
            rn += r[i] * r[i];
        }
        if (rn < 1e-16 * bn) break;
        prec(r, z);
        double rz2 = 0;
        for (int i = 0; i < n; ++i) rz2 += r[i] * z[i];
        double beta = rz2 / rz;
        rz = rz2;
        for (int i = 0; i < n; ++i) p[i] = z[i] + beta * p[i];
    }
}

}  // namespace stitchscan
