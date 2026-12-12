// cap_probe_bench.cpp — reference test bench for libcap_probe.
//
// Build (see Makefile):
//   g++ -std=c++17 -O2 -Iinclude bench/bench.cpp -Lbuild -lcap_probe -o build/cap_probe_bench
//
// Runs the documented y=(8,8,8) three-step sequence through the public C++
// API and checks the fine-grid B readings against 0.932 / 1.631 / -0.493 V
// (5 mV), the skip pattern (step 2 exceeds +-1 V and is skipped), and the
// 1e-7 charge-retention bookkeeping across the skip.  With --json it emits a
// machine-readable report (including peak RSS) on stdout.
#include "cap_probe/cap_probe.hpp"
#include "json_min.hpp"

#include <sys/resource.h>

#include <cmath>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

using namespace capprobe;
using jsonmin::Value;

static long peak_rss_kib() {
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0) return ru.ru_maxrss;  // KiB on Linux
    return -1;
}

template <class T>
static Value arr3(const std::array<T, 3>& a) {
    return jsonmin::arr({jsonmin::num(static_cast<double>(a[0])),
                         jsonmin::num(static_cast<double>(a[1])),
                         jsonmin::num(static_cast<double>(a[2]))});
}

int main(int argc, char** argv) {
    bool json_out = false;
    int coarse_n = kDefaultCoarseIntervals;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--json") json_out = true;
        else if (a == "--coarse" && i + 1 < argc) coarse_n = std::atoi(argv[++i]);
        else if (a == "--help" || a == "-h") {
            std::cout << "usage: cap_probe_bench [--json] [--coarse N]\n";
            return 0;
        }
    }

    GridConfig cfg;
    cfg.coarse_intervals = coarse_n;
    if (auto err = cfg.validate(); !err.empty()) {
        std::cerr << "invalid grid config: " << err << "\n";
        return 2;
    }
    const std::array<int, 3> y{8, 8, 8};
    std::vector<StepSpec> steps = canonical_steps();
    const std::array<double, 3> anchor = canonical_anchor_b_fine();

    ModelPair models;
    Status st = build_models(y, cfg, models);
    if (!st.ok()) {
        std::cerr << "build_models failed: " << st.message << "\n";
        return 2;
    }
    Chain chain(models);
    std::vector<StepResult> res;
    res.reserve(steps.size());
    for (size_t i = 0; i < steps.size(); ++i) {
        Status rst;
        StepResult r = chain.apply(steps[i], rst);
        if (!rst.ok()) {
            std::cerr << "step " << i + 1 << " failed: " << rst.message << "\n";
            return 2;
        }
        res.push_back(std::move(r));
    }

    struct Check { std::string name; bool pass; std::string detail; };
    std::vector<Check> checks;
    bool all_pass = true;
    auto add_check = [&](const std::string& name, bool pass, const std::string& detail) {
        checks.push_back({name, pass, detail});
        all_pass = all_pass && pass;
    };

    const double tol = 0.005;
    for (int k = 0; k < 3; ++k) {
        double err = res[k].b_voltage_fine - anchor[k];
        bool ok = std::fabs(err) <= tol;
        char buf[160];
        std::snprintf(buf, sizeof(buf), "B_fine=%+.6f V expected %+.3f err=%+.6f V (tol 0.005)",
                     res[k].b_voltage_fine, anchor[k], err);
        add_check("anchor_step_" + std::to_string(k + 1), ok, buf);
    }
    const int expected_skip[3] = {0, 1, 0};
    for (int k = 0; k < 3; ++k) {
        bool ok = (res[k].skipped ? 1 : 0) == expected_skip[k];
        add_check("skip_pattern_step_" + std::to_string(k + 1), ok,
                  std::string("skipped=") + (res[k].skipped ? "true" : "false") +
                      " (fine |B|=" + std::to_string(std::fabs(res[k].b_voltage_fine)) + ")");
    }
    // Charge bookkeeping across the skip (absolute tolerance 1e-7).
    {
        double drift1 = std::fabs(res[0].state_charge[1] - res[0].charge_coarse[1]);
        add_check("commit_step1_charges", drift1 <= 1e-7,
                  "|state qB - returned qB|=" + std::to_string(drift1));
        double skip_hold = std::max(
            std::fabs(res[1].state_charge[0] - res[0].state_charge[0]),
            std::max(std::fabs(res[1].state_charge[1] - res[0].state_charge[1]),
                     std::fabs(res[1].state_charge[2] - res[0].state_charge[2])));
        add_check("skip_step2_holds_state", skip_hold <= 1e-7,
                  "max state drift after skipped step=" + std::to_string(skip_hold));
        // Step 3's floating B charge must be q_B of the last passed state (step 1).
        double q3 = res[2].floating_group_q.empty() ? 0.0 : res[2].floating_group_q[0];
        double carry_err = std::fabs(q3 - res[0].charge_coarse[1]);
        add_check("step3_carries_step1_qB", carry_err <= 1e-7,
                  "Q_B(step3)=" + std::to_string(q3) + " qB(step1)=" +
                      std::to_string(res[0].charge_coarse[1]) + " drift=" + std::to_string(carry_err));
        double drift3 = std::fabs(res[2].state_charge[1] - res[2].charge_coarse[1]);
        add_check("commit_step3_charges", drift3 <= 1e-7,
                  "|state qB after step3 - returned qB|=" + std::to_string(drift3));
    }
    // Solver quality.
    double maxres = 0.0;
    for (int f = 0; f < 3; ++f)
        maxres = std::max(maxres, std::max(models.coarse.stats.rel_residual[f],
                                            models.fine.stats.rel_residual[f]));
    add_check("cg_residuals", maxres < 1e-8, "max relative PCG residual=" + std::to_string(maxres));

    long rss = peak_rss_kib();
    add_check("memory_under_64MiB", rss >= 0 && rss / 1024.0 < 64.0,
              "peak RSS=" + std::to_string(rss) + " KiB (" +
                  std::to_string(rss / 1024.0) + " MiB)");

    if (json_out) {
        Value root = jsonmin::obj({
            {"tool", jsonmin::str("cap_probe_bench")},
            {"version", jsonmin::str(version())},
            {"y", arr3(y)},
            {"grid", jsonmin::obj({
                {"coarse_intervals", jsonmin::num(cfg.coarse_intervals)},
                {"fine_intervals", jsonmin::num(cfg.fine_intervals())}})},
            {"peak_rss_kib", jsonmin::num(rss)},
            {"anchor_expected_fine", arr3(anchor)},
            {"tolerance_v", jsonmin::num(tol)},
            {"passed", jsonmin::boolean(all_pass)},
        });
        Value steps_j = jsonmin::Value();
        steps_j.type = Value::Array;
        for (int k = 0; k < 3; ++k) {
            Value sj = jsonmin::obj({
                {"index", jsonmin::num(k + 1)},
                {"skipped", jsonmin::boolean(res[k].skipped)},
                {"b_voltage_coarse", jsonmin::num(res[k].b_voltage_coarse)},
                {"b_voltage_fine", jsonmin::num(res[k].b_voltage_fine)},
                {"anchor_fine", jsonmin::num(anchor[k])},
                {"anchor_error_v", jsonmin::num(res[k].b_voltage_fine - anchor[k])},
                {"voltage_coarse", arr3(res[k].voltage_coarse)},
                {"charge_coarse", arr3(res[k].charge_coarse)},
                {"voltage_fine", arr3(res[k].voltage_fine)},
                {"charge_fine", arr3(res[k].charge_fine)},
                {"state_charge", arr3(res[k].state_charge)},
            });
            steps_j.array.push_back(std::move(sj));
        }
        root.object.push_back({"steps", std::move(steps_j)});
        Value checks_j;
        checks_j.type = Value::Array;
        for (const Check& c : checks) {
            checks_j.array.push_back(jsonmin::obj({
                {"name", jsonmin::str(c.name)},
                {"pass", jsonmin::boolean(c.pass)},
                {"detail", jsonmin::str(c.detail)}}));
        }
        root.object.push_back({"checks", std::move(checks_j)});
        std::cout << jsonmin::dump(root, true) << "\n";
    } else {
        std::cout << "cap_probe bench v" << version()
                  << "  y=(8,8,8)  grid N=" << cfg.coarse_intervals
                  << " / " << cfg.fine_intervals() << "\n";
        std::cout << "----------------------------------------------------------------------------\n";
        std::cout << "step skip  B_coarse(V)  B_fine(V)   anchor(V)  err(mV)\n";
        for (int k = 0; k < 3; ++k) {
            std::printf("%d     %-5s  %+9.6f  %+9.6f  %+8.3f  %+8.3f\n", k + 1,
                        res[k].skipped ? "YES" : "no", res[k].b_voltage_coarse,
                        res[k].b_voltage_fine, anchor[k],
                        1000.0 * (res[k].b_voltage_fine - anchor[k]));
        }
        std::cout << "----------------------------------------------------------------------------\n";
        for (int k = 0; k < 3; ++k) {
            std::printf("step %d charge/unit-length (coarse): A=%+.6f B=%+.6f C=%+.6f\n",
                         k + 1, res[k].charge_coarse[0], res[k].charge_coarse[1],
                         res[k].charge_coarse[2]);
        }
        std::cout << "peak RSS: " << rss << " KiB (" << rss / 1024.0 << " MiB)\n";
        std::cout << "checks:\n";
        for (const Check& c : checks)
            std::cout << "  [" << (c.pass ? "PASS" : "FAIL") << "] " << c.name << " — "
                      << c.detail << "\n";
        std::cout << (all_pass ? "ALL CHECKS PASSED\n" : "SOME CHECKS FAILED\n");
    }
    return all_pass ? 0 : 1;
}
