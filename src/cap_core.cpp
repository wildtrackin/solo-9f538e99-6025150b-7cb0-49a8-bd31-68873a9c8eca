// cap_core.cpp — implementation of the cap_probe C++ API.
//
// Numerical pipeline (validated against an independent matrix-free CG build):
//   1. Node-centred uniform FD grid on [0,16]^2.  Electrode squares are mask
//      blocks of conductor nodes held at their group potential; the outer box
//      wall is the grounded Dirichlet boundary.
//   2. The dielectric Laplace operator is a symmetric SPD 5-point matrix (CSR).
//      It is factored once per grid with IC(0) and the three capacitance
//      basis RHS (electrode f at 1 V, others 0 V) are solved by PCG.
//   3. Crossing-link flux gives the per-unit-length charge
//          q_e = sum_{links crossing electrode e} (V_e - V_neighbour)
//      (the grid spacing cancels because the link length and the face length
//      are both h in the node-centred FD/finite-volume balance, eps = 1).
//      These three basis solves define the discrete capacitance matrix C.
//   4. Any wiring step is then an exact K<=3 linear system in the group
//      voltages using C; floating rows impose the carried charge sum.
//   5. The chain applies the +/-1 V fine-grid gate and only commits charges
//      of passed steps.
#include "cap_probe/cap_probe.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace capprobe {

namespace {

// ---------------------------------------------------------------------------
// Small CSR matrix and IC(0)-preconditioned CG solver
// ---------------------------------------------------------------------------
struct CSR {
    int n = 0;
    std::vector<int> rp;
    std::vector<int> ci;
    std::vector<double> va;

    double get(int r, int c) const {
        for (int k = rp[r]; k < rp[r + 1]; ++k)
            if (ci[k] == c) return va[k];
        return 0.0;
    }
    void matvec(const std::vector<double>& x, std::vector<double>& y) const {
        for (int r = 0; r < n; ++r) {
            double s = 0.0;
            for (int k = rp[r]; k < rp[r + 1]; ++k) s += va[k] * x[ci[k]];
            y[r] = s;
        }
    }
};

struct IC {
    CSR L;                                  // lower triangular factor CSR
    std::vector<std::vector<std::pair<int, double>>> lt;  // column -> (row, Lij)
    std::vector<double> diag;               // L[i,i]
};

IC ic0_factor(const CSR& A) {
    const int n = A.n;
    IC ic;
    std::vector<std::vector<std::pair<int, double>>> lower(n);
    for (int i = 0; i < n; ++i) {
        std::vector<int> cols;
        for (int k = A.rp[i]; k < A.rp[i + 1]; ++k)
            if (A.ci[k] <= i) cols.push_back(A.ci[k]);
        std::sort(cols.begin(), cols.end());
        std::vector<double> vals(cols.size(), 0.0);
        for (size_t ti = 0; ti < cols.size(); ++ti) {
            const int j = cols[ti];
            double s = A.get(i, j);
            for (size_t ta = 0; ta < ti; ++ta) {
                const int t = cols[ta];
                double lit = 0.0, ljt = 0.0;
                for (const auto& pr : lower[i]) if (pr.first == t) { lit = pr.second; break; }
                for (const auto& pr : lower[j]) if (pr.first == t) { ljt = pr.second; break; }
                s -= lit * ljt;
            }
            if (i == j) {
                if (!(s > 0.0)) s = 1e-30;  // guarded (matrix is SPD)
                vals[ti] = std::sqrt(s);
                ic.diag.push_back(vals[ti]);
            } else {
                vals[ti] = s / ic.diag[j];
            }
            lower[i].push_back({j, vals[ti]});
        }
    }
    ic.L.n = n;
    ic.L.rp.assign(n + 1, 0);
    for (int i = 0; i < n; ++i) ic.L.rp[i + 1] = ic.L.rp[i] + (int)lower[i].size();
    ic.L.ci.resize(ic.L.rp[n]);
    ic.L.va.resize(ic.L.rp[n]);
    for (int i = 0; i < n; ++i)
        for (size_t t = 0; t < lower[i].size(); ++t) {
            ic.L.ci[ic.L.rp[i] + (int)t] = lower[i][t].first;
            ic.L.va[ic.L.rp[i] + (int)t] = lower[i][t].second;
        }
    ic.lt.assign(n, {});
    for (int i = 0; i < n; ++i)
        for (const auto& pr : lower[i]) ic.lt[pr.first].push_back({i, pr.second});
    return ic;
}

// Solve (L L^T) z = r.
std::vector<double> ic_solve(const IC& ic, const std::vector<double>& b) {
    const int n = ic.L.n;
    std::vector<double> y(n), z(n);
    for (int i = 0; i < n; ++i) {
        double s = b[i];
        for (int k = ic.L.rp[i]; k < ic.L.rp[i + 1]; ++k) {
            const int j = ic.L.ci[k];
            if (j < i) s -= ic.L.va[k] * y[j];
        }
        y[i] = s / ic.diag[i];
    }
    for (int i = n - 1; i >= 0; --i) {
        double s = y[i];
        for (const auto& pr : ic.lt[i]) {
            const int j = pr.first;
            if (j > i) s -= pr.second * z[j];
        }
        z[i] = s / ic.diag[i];
    }
    return z;
}

double dotv(const std::vector<double>& a, const std::vector<double>& b) {
    double s = 0.0;
    for (size_t i = 0; i < a.size(); ++i) s += a[i] * b[i];
    return s;
}

// PCG with IC(0) preconditioner. Returns false only if the residual cannot
// reach a safe tolerance within maxit.
bool pcg_solve(const CSR& A, const IC& ic, const std::vector<double>& b,
               double tol, int maxit, std::vector<double>& x,
               int& it_used, double& rel_res) {
    const int n = A.n;
    x.assign(n, 0.0);
    std::vector<double> r(n), z(n), p(n), ap(n), ax(n);
    A.matvec(x, r);
    for (int i = 0; i < n; ++i) r[i] = b[i] - r[i];
    const double bn = std::sqrt(dotv(b, b));
    double rn = std::sqrt(dotv(r, r));
    const double scale = std::max(1.0, bn);
    if (rn <= tol * scale) { it_used = 0; rel_res = rn / scale; return true; }
    z = ic_solve(ic, r);
    p = z;
    double rz = dotv(r, z);
    it_used = 0;
    for (; it_used < maxit; ++it_used) {
        A.matvec(p, ap);
        const double pAp = dotv(p, ap);
        if (!(pAp > 0.0)) { rel_res = std::numeric_limits<double>::infinity(); return false; }
        const double alpha = rz / pAp;
        for (int i = 0; i < n; ++i) { x[i] += alpha * p[i]; r[i] -= alpha * ap[i]; }
        rn = std::sqrt(dotv(r, r));
        if (rn <= tol * scale) { ++it_used; break; }
        z = ic_solve(ic, r);
        const double rz_new = dotv(r, z);
        const double beta = rz_new / rz;
        for (int i = 0; i < n; ++i) p[i] = z[i] + beta * p[i];
        rz = rz_new;
    }
    A.matvec(x, ax);
    double rr = 0.0;
    for (int i = 0; i < n; ++i) { const double d = ax[i] - b[i]; rr += d * d; }
    rel_res = std::sqrt(rr) / scale;
    return rel_res < 1e-8;
}

// ---------------------------------------------------------------------------
// Grid / geometry
// ---------------------------------------------------------------------------
struct Grid {
    int N = 0;                 // intervals per side (h = 16/N)
    int n = 0;                 // nodes per side = N+1
    int total = 0;
    int ndof = 0;
    std::vector<int> electrode;  // node -> electrode id 0..2, else -1
    std::vector<int> dof_of;     // free dielectric dof >=0; -1 electrode; -2 wall
};

int node_id(const Grid& g, int i, int j) { return j * g.n + i; }

Grid build_grid(int N, const std::array<int, 3>& y) {
    Grid g;
    g.N = N;
    g.n = N + 1;
    g.total = g.n * g.n;
    const double h = kBoxSize / N;
    g.electrode.assign(g.total, -1);
    for (int e = 0; e < 3; ++e) {
        const double cx = kCenterX[e];
        const double cy = static_cast<double>(y[e]);
        for (int j = 0; j <= N; ++j) {
            const double yy = j * h;
            for (int i = 0; i <= N; ++i) {
                const double xx = i * h;
                if (xx >= cx - kElectrodeHalf - 1e-12 && xx <= cx + kElectrodeHalf + 1e-12 &&
                    yy >= cy - kElectrodeHalf - 1e-12 && yy <= cy + kElectrodeHalf + 1e-12) {
                    g.electrode[node_id(g, i, j)] = e;
                }
            }
        }
    }
    g.dof_of.assign(g.total, -1);
    g.ndof = 0;
    for (int j = 0; j < g.n; ++j)
        for (int i = 0; i < g.n; ++i) {
            const int p = node_id(g, i, j);
            if (i == 0 || i == N || j == 0 || j == N) g.dof_of[p] = -2;
            else if (g.electrode[p] >= 0) g.dof_of[p] = -1;
            else g.dof_of[p] = g.ndof++;
        }
    return g;
}

CSR build_laplace_matrix(const Grid& g) {
    const int N = g.N;
    const int di[4] = {1, -1, 0, 0};
    const int dj[4] = {0, 0, 1, -1};
    std::vector<std::vector<int>> rows(g.ndof);
    for (int j = 1; j < N; ++j) {
        for (int i = 1; i < N; ++i) {
            const int d = g.dof_of[node_id(g, i, j)];
            if (d < 0) continue;
            rows[d].push_back(d);
            for (int q = 0; q < 4; ++q) {
                const int ni = i + di[q], nj = j + dj[q];
                if (ni < 0 || nj < 0 || ni > N || nj > N) continue;
                const int np = node_id(g, ni, nj);
                if (g.dof_of[np] >= 0) rows[d].push_back(g.dof_of[np]);
                // Dirichlet neighbours (wall V=0 or electrode V=fixed) enter rhs.
            }
            std::sort(rows[d].begin(), rows[d].end());
            rows[d].erase(std::unique(rows[d].begin(), rows[d].end()), rows[d].end());
        }
    }
    CSR A;
    A.n = g.ndof;
    A.rp.assign(g.ndof + 1, 0);
    for (int d = 0; d < g.ndof; ++d) A.rp[d + 1] = A.rp[d] + (int)rows[d].size();
    A.ci.resize(A.rp[g.ndof]);
    A.va.assign(A.rp[g.ndof], 0.0);
    for (int d = 0; d < g.ndof; ++d)
        for (int k = A.rp[d], t = 0; k < A.rp[d + 1]; ++k, ++t) {
            A.ci[k] = rows[d][t];
            A.va[k] = (rows[d][t] == d ? 4.0 : -1.0);
        }
    return A;
}

std::vector<double> make_rhs(const Grid& g, const std::array<double, 3>& vfix) {
    const int N = g.N;
    const int di[4] = {1, -1, 0, 0};
    const int dj[4] = {0, 0, 1, -1};
    std::vector<double> b(g.ndof, 0.0);
    for (int j = 1; j < N; ++j) {
        for (int i = 1; i < N; ++i) {
            const int d = g.dof_of[node_id(g, i, j)];
            if (d < 0) continue;
            for (int q = 0; q < 4; ++q) {
                const int ni = i + di[q], nj = j + dj[q];
                if (ni < 0 || nj < 0 || ni > N || nj > N) continue;
                const int np = node_id(g, ni, nj);
                if (g.dof_of[np] == -1) b[d] += vfix[g.electrode[np]];
                // wall nodes (dof -2) are grounded: contribution 0
            }
        }
    }
    return b;
}

// Crossing-link flux charge per electrode: q_e = sum (V_e - V_d).
std::array<double, 3> extract_charges(const Grid& g,
                                      const std::array<double, 3>& vfix,
                                      const std::vector<double>& x) {
    const int N = g.N;
    const int di[4] = {1, -1, 0, 0};
    const int dj[4] = {0, 0, 1, -1};
    std::array<double, 3> q{0.0, 0.0, 0.0};
    for (int p = 0; p < g.total; ++p) {
        const int e = g.electrode[p];
        if (e < 0) continue;
        const int i = p % g.n, j = p / g.n;
        for (int qq = 0; qq < 4; ++qq) {
            const int ni = i + di[qq], nj = j + dj[qq];
            if (ni < 0 || nj < 0 || ni > N || nj > N) continue;
            const int np = node_id(g, ni, nj);
            if (g.dof_of[np] >= 0) q[e] += vfix[e] - x[g.dof_of[np]];
        }
    }
    return q;
}

// Build one CapModel (3 capacitance basis solves; matrix+IC reused).
Status build_cap_model(int N, const std::array<int, 3>& y, const GridConfig& cfg,
                       CapModel& model) {
    Grid g = build_grid(N, y);
    CSR A = build_laplace_matrix(g);
    IC ic = ic0_factor(A);
    model.intervals = N;
    for (int f = 0; f < 3; ++f) {
        std::array<double, 3> v{0.0, 0.0, 0.0};
        v[f] = 1.0;
        std::vector<double> b = make_rhs(g, v);
        std::vector<double> x;
        int it = 0;
        double rel = 0.0;
        if (!pcg_solve(A, ic, b, cfg.cg_tol, cfg.cg_max_iter, x, it, rel)) {
            return Status::error(3, "CG basis solve failed at N=" + std::to_string(N) +
                                        " f=" + std::to_string(f) + " relres=" +
                                        std::to_string(rel));
        }
        auto q = extract_charges(g, v, x);
        for (int e = 0; e < 3; ++e) model.C[e][f] = q[e];
        model.stats.cg_iters[f] = it;
        model.stats.rel_residual[f] = rel;
    }
    return Status::success();
}

// Solve the K-group reduction for one step on one CapModel.
Status solve_groups(const CapModel& M, const StepSpec& step,
                    const std::array<double, 3>& state_q,
                    std::array<double, 3>& v_electrode,
                    std::array<double, 3>& q_electrode,
                    std::vector<double>& floating_q) {
    const int K = static_cast<int>(step.groups.size());
    if (K < 1 || K > kMaxGroups) return Status::error(2, "bad group count");
    std::array<int, 3> group_of{-1, -1, -1};
    for (int g = 0; g < K; ++g)
        for (int e : step.groups[g].electrodes) {
            if (e < 0 || e > 2 || group_of[e] != -1)
                return Status::error(2, "electrode membership invalid");
            group_of[e] = g;
        }
    for (int e = 0; e < 3; ++e)
        if (group_of[e] == -1) return Status::error(2, "electrode not grouped");

    std::vector<std::vector<double>> A(K, std::vector<double>(K, 0.0));
    std::vector<double> b(K, 0.0);
    for (int g = 0; g < K; ++g)
        for (int gp = 0; gp < K; ++gp) {
            double s = 0.0;
            for (int e : step.groups[g].electrodes)
                for (int f : step.groups[gp].electrodes) s += M.C[e][f];
            A[g][gp] = s;
        }
    floating_q.clear();
    for (int g = 0; g < K; ++g) {
        const GroupSpec& gs = step.groups[g];
        if (gs.mode == GroupMode::Voltage) {
            for (int gp = 0; gp < K; ++gp) A[g][gp] = (gp == g ? 1.0 : 0.0);
            b[g] = gs.voltage;
        } else {
            double Q = 0.0;
            for (int e : gs.electrodes) Q += state_q[e];
            b[g] = Q;
            floating_q.push_back(Q);
        }
    }
    // Gaussian elimination with partial pivoting.
    for (int col = 0; col < K; ++col) {
        int piv = col;
        for (int r = col + 1; r < K; ++r)
            if (std::fabs(A[r][col]) > std::fabs(A[piv][col])) piv = r;
        if (std::fabs(A[piv][col]) < 1e-14)
            return Status::error(3, "group system singular");
        std::swap(A[piv], A[col]);
        std::swap(b[piv], b[col]);
        for (int r = col + 1; r < K; ++r) {
            const double f = A[r][col] / A[col][col];
            for (int c = col; c < K; ++c) A[r][c] -= f * A[col][c];
            b[r] -= f * b[col];
        }
    }
    std::vector<double> vg(K, 0.0);
    for (int g = K - 1; g >= 0; --g) {
        double s = b[g];
        for (int c = g + 1; c < K; ++c) s -= A[g][c] * vg[c];
        vg[g] = s / A[g][g];
    }
    for (int e = 0; e < 3; ++e) v_electrode[e] = vg[group_of[e]];
    for (int e = 0; e < 3; ++e) {
        double q = 0.0;
        for (int gp = 0; gp < K; ++gp)
            for (int f : step.groups[gp].electrodes) q += M.C[e][f] * vg[gp];
        q_electrode[e] = q;
    }
    return Status::success();
}

}  // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
std::string GridConfig::validate() const {
    if (coarse_intervals < 16 || coarse_intervals > kMaxCoarseIntervals)
        return "coarse_intervals must be in [16,192]";
    if (refine_factor < 1 || refine_factor > 4) return "refine_factor must be in [1,4]";
    if (fine_intervals() > kMaxCoarseIntervals * 2)
        return "fine grid exceeds the 64 MiB memory guard (max 384 intervals)";
    if (!(cg_tol > 0.0) || cg_tol < 1e-14) return "cg_tol out of range";
    if (cg_max_iter < 10 || cg_max_iter > 20000) return "cg_max_iter out of range";
    return {};
}

Status validate_y(const std::array<int, 3>& y) {
    for (int e = 0; e < 3; ++e)
        if (y[e] < kYMin || y[e] > kYMax)
            return Status::error(1, "center y for electrode " + std::string(electrode_name(e)) +
                                         " must be an integer in [3,13], got " +
                                         std::to_string(y[e]));
    return Status::success();
}

Status validate_step(const StepSpec& step) {
    if (step.groups.empty() || step.groups.size() > kMaxGroups)
        return Status::error(2, "a step must have 1..3 groups");
    std::array<bool, 3> seen{false, false, false};
    for (const GroupSpec& g : step.groups) {
        if (g.electrodes.empty()) return Status::error(2, "empty group");
        for (int e : g.electrodes) {
            if (e < 0 || e > 2) return Status::error(2, "electrode id must be 0,1,2");
            if (seen[e]) return Status::error(2, "electrode appears in multiple groups");
            seen[e] = true;
        }
        if (g.mode == GroupMode::Voltage) {
            if (!std::isfinite(g.voltage) || g.voltage < kSourceMin || g.voltage > kSourceMax)
                return Status::error(2, "voltage source must be finite in [-3,3] V");
        }
    }
    if (!seen[0] || !seen[1] || !seen[2])
        return Status::error(2, "every electrode A,B,C must belong to exactly one group");
    return Status::success();
}

Status validate_steps(const std::vector<StepSpec>& steps) {
    if (steps.empty() || steps.size() > kMaxSteps)
        return Status::error(2, "number of steps must be in [1,32]");
    for (size_t i = 0; i < steps.size(); ++i) {
        Status st = validate_step(steps[i]);
        if (!st.ok()) {
            st.message = "step " + std::to_string(i + 1) + ": " + st.message;
            return st;
        }
    }
    return Status::success();
}

Status build_models(const std::array<int, 3>& y, const GridConfig& cfg, ModelPair& out) {
    if (auto err = cfg.validate(); !err.empty()) return Status::error(1, err);
    Status sy = validate_y(y);
    if (!sy.ok()) return sy;
    Status sc = build_cap_model(cfg.coarse_intervals, y, cfg, out.coarse);
    if (!sc.ok()) return sc;
    Status sf = build_cap_model(cfg.fine_intervals(), y, cfg, out.fine);
    if (!sf.ok()) return sf;
    return Status::success();
}

StepResult Chain::apply(const StepSpec& step, Status& st) {
    StepResult res;
    st = validate_step(step);
    if (!st.ok()) return res;

    std::array<double, 3> vc{}, qc{}, vf{}, qf{};
    std::vector<double> fq;
    Status sc = solve_groups(models_.coarse, step, state_charge_, vc, qc, fq);
    if (!sc.ok()) { st = sc; return res; }
    Status sf = solve_groups(models_.fine, step, state_charge_, vf, qf, fq);
    if (!sf.ok()) { st = sf; return res; }

    res.voltage_coarse = vc;
    res.charge_coarse = qc;
    res.voltage_fine = vf;
    res.charge_fine = qf;
    res.b_voltage_coarse = vc[1];
    res.b_voltage_fine = vf[1];
    res.floating_group_q = fq;
    res.skipped = std::fabs(vf[1]) > kGateVoltage;
    if (!res.skipped) {
        // Commit exactly the trial-grid charges returned to the caller, so the
        // next floating constraint is the exact sum of previously reported q.
        state_charge_ = qc;
    }
    res.state_charge = state_charge_;
    st = Status::success();
    return res;
}

Status solve_sequence(const std::array<int, 3>& y,
                      const std::vector<StepSpec>& steps,
                      const GridConfig& cfg,
                      std::vector<StepResult>& results) {
    Status sy = validate_y(y);
    if (!sy.ok()) return sy;
    Status ss = validate_steps(steps);
    if (!ss.ok()) return ss;
    ModelPair models;
    Status sb = build_models(y, cfg, models);
    if (!sb.ok()) return sb;
    Chain chain(models);
    results.clear();
    results.reserve(steps.size());
    for (size_t i = 0; i < steps.size(); ++i) {
        Status st;
        StepResult r = chain.apply(steps[i], st);
        if (!st.ok()) {
            st.message = "step " + std::to_string(i + 1) + ": " + st.message;
            return st;
        }
        results.push_back(std::move(r));
    }
    return Status::success();
}

std::vector<StepSpec> canonical_steps() {
    std::vector<StepSpec> steps(3);
    // Step 1: AB shorted + floating (initial charge 0); C at +3 V.
    steps[0].groups = {
        {{0, 1}, GroupMode::Float, 0.0},
        {{2}, GroupMode::Voltage, 3.0},
    };
    // Step 2: BC shorted + floating (Q carried from step 1); A grounded (0 V).
    steps[1].groups = {
        {{1, 2}, GroupMode::Float, 0.0},
        {{0}, GroupMode::Voltage, 0.0},
    };
    // Step 3: B alone floating (keeps the last passed state = step 1); A,C ground.
    steps[2].groups = {
        {{1}, GroupMode::Float, 0.0},
        {{0}, GroupMode::Voltage, 0.0},
        {{2}, GroupMode::Voltage, 0.0},
    };
    return steps;
}

std::array<double, 3> canonical_anchor_b_fine() {
    return {0.932, 1.631, -0.493};
}

const char* version() { return "1.0.0"; }

const char* electrode_name(int e) {
    static const char* names[3] = {"A", "B", "C"};
    return (e >= 0 && e < 3) ? names[e] : "?";
}

}  // namespace capprobe
