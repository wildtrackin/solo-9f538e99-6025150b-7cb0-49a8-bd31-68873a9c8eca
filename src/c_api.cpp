// c_api.cpp — extern "C" implementation of cap_probe.h over the C++ core.
#include "cap_probe/cap_probe.h"
#include "cap_probe/cap_probe.hpp"

#include <array>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

void set_err(char* err, int err_len, const std::string& msg) {
    if (err && err_len > 0) {
        std::snprintf(err, static_cast<size_t>(err_len), "%s", msg.c_str());
        err[err_len - 1] = '\0';
    }
}

capprobe::GridConfig make_config(const cap_options_t* opt) {
    capprobe::GridConfig cfg;
    if (opt) {
        if (opt->coarse_intervals > 0) cfg.coarse_intervals = opt->coarse_intervals;
        if (opt->refine_factor > 0) cfg.refine_factor = opt->refine_factor;
        if (opt->cg_tol > 0.0) cfg.cg_tol = opt->cg_tol;
    }
    return cfg;
}

capprobe::StepSpec to_cpp_step(const cap_step_t& s) {
    capprobe::StepSpec out;
    out.groups.reserve(s.n_groups);
    for (int g = 0; g < s.n_groups && g < CAP_PROBE_MAX_GROUPS; ++g) {
        const cap_group_t& gs = s.groups[g];
        capprobe::GroupSpec gm;
        for (int e = 0; e < gs.n_electrodes && e < CAP_PROBE_MAX_ELECTRODES; ++e)
            gm.electrodes.push_back(gs.electrodes[e]);
        gm.mode = (gs.mode == CAP_PROBE_VOLTAGE) ? capprobe::GroupMode::Voltage
                                                : capprobe::GroupMode::Float;
        gm.voltage = gs.voltage;
        out.groups.push_back(std::move(gm));
    }
    return out;
}

void to_c_result(const capprobe::StepResult& r, const capprobe::ModelPair& mp,
                 cap_step_result_t* out) {
    std::memset(out, 0, sizeof(*out));
    for (int e = 0; e < 3; ++e) {
        out->voltage_coarse[e] = r.voltage_coarse[e];
        out->charge_coarse[e] = r.charge_coarse[e];
        out->voltage_fine[e] = r.voltage_fine[e];
        out->charge_fine[e] = r.charge_fine[e];
        out->state_charge[e] = r.state_charge[e];
    }
    out->b_voltage_coarse = r.b_voltage_coarse;
    out->b_voltage_fine = r.b_voltage_fine;
    out->skipped = r.skipped ? 1 : 0;
    out->n_floating_groups = static_cast<int>(
        std::min<size_t>(r.floating_group_q.size(), CAP_PROBE_MAX_GROUPS));
    for (int g = 0; g < out->n_floating_groups; ++g)
        out->floating_group_q[g] = r.floating_group_q[g];
    int itc = 0, itf = 0;
    double rc = 0.0, rf = 0.0;
    for (int f = 0; f < 3; ++f) {
        itc += mp.coarse.stats.cg_iters[f];
        itf += mp.fine.stats.cg_iters[f];
        rc = std::max(rc, mp.coarse.stats.rel_residual[f]);
        rf = std::max(rf, mp.fine.stats.rel_residual[f]);
    }
    out->cg_iters_coarse_total = itc;
    out->cg_iters_fine_total = itf;
    out->rel_residual_coarse_max = rc;
    out->rel_residual_fine_max = rf;
}

}  // namespace

struct cap_session {
    std::array<int, 3> y;
    capprobe::GridConfig cfg;
    std::unique_ptr<capprobe::ModelPair> models;
    std::unique_ptr<capprobe::Chain> chain;
};

extern "C" int cap_probe_run(const int y[CAP_PROBE_MAX_ELECTRODES],
                             const cap_step_t* steps, int n_steps,
                             cap_step_result_t* results, int result_cap,
                             const cap_options_t* opt,
                             char* err, int err_len) {
    if (!y || !steps || n_steps < 1 || n_steps > CAP_PROBE_MAX_STEPS) {
        set_err(err, err_len, "invalid arguments: y/steps/n_steps");
        return 1;
    }
    if (!results || result_cap < n_steps) {
        set_err(err, err_len, "results buffer too small");
        return 1;
    }
    std::array<int, 3> ya{y[0], y[1], y[2]};
    capprobe::GridConfig cfg = make_config(opt);
    capprobe::ModelPair models;
    capprobe::Status st = capprobe::build_models(ya, cfg, models);
    if (!st.ok()) { set_err(err, err_len, st.message); return st.code; }

    capprobe::Chain chain(models);
    for (int i = 0; i < n_steps; ++i) {
        capprobe::StepSpec spec = to_cpp_step(steps[i]);
        capprobe::Status rst;
        capprobe::StepResult r = chain.apply(spec, rst);
        if (!rst.ok()) {
            std::string msg = "step " + std::to_string(i + 1) + ": " + rst.message;
            set_err(err, err_len, msg);
            return rst.code;
        }
        to_c_result(r, models, &results[i]);
    }
    return 0;
}

extern "C" cap_session_t* cap_session_create(const int y[CAP_PROBE_MAX_ELECTRODES],
                                             const cap_options_t* opt,
                                             char* err, int err_len) {
    if (!y) { set_err(err, err_len, "null y"); return nullptr; }
    auto* s = new cap_session();
    s->y = {y[0], y[1], y[2]};
    s->cfg = make_config(opt);
    s->models = std::make_unique<capprobe::ModelPair>();
    capprobe::Status st = capprobe::build_models(s->y, s->cfg, *s->models);
    if (!st.ok()) {
        set_err(err, err_len, st.message);
        delete s;
        return nullptr;
    }
    s->chain = std::make_unique<capprobe::Chain>(*s->models);
    return reinterpret_cast<cap_session_t*>(s);
}

extern "C" int cap_session_step(cap_session_t* session, const cap_step_t* step,
                                cap_step_result_t* out) {
    if (!session || !step || !out) return 1;
    auto* s = reinterpret_cast<cap_session*>(session);
    capprobe::StepSpec spec = to_cpp_step(*step);
    capprobe::Status st;
    capprobe::StepResult r = s->chain->apply(spec, st);
    if (!st.ok()) return st.code;
    to_c_result(r, *s->models, out);
    return 0;
}

extern "C" void cap_session_destroy(cap_session_t* session) {
    delete reinterpret_cast<cap_session*>(session);
}

extern "C" const char* cap_probe_version(void) { return CAP_PROBE_VERSION; }

extern "C" void cap_probe_canonical_steps(cap_step_t out_steps[CAP_PROBE_MAX_STEPS],
                                         int* n_steps) {
    auto canonical = capprobe::canonical_steps();
    int n = static_cast<int>(canonical.size());
    if (n_steps) *n_steps = n;
    for (int i = 0; i < n; ++i) {
        cap_step_t& cs = out_steps[i];
        std::memset(&cs, 0, sizeof(cs));
        cs.n_groups = static_cast<int>(canonical[i].groups.size());
        for (int g = 0; g < cs.n_groups; ++g) {
            const auto& gm = canonical[i].groups[g];
            cs.groups[g].n_electrodes = static_cast<int>(gm.electrodes.size());
            for (int e = 0; e < cs.groups[g].n_electrodes; ++e)
                cs.groups[g].electrodes[e] = gm.electrodes[e];
            cs.groups[g].mode = (gm.mode == capprobe::GroupMode::Voltage)
                                    ? CAP_PROBE_VOLTAGE : CAP_PROBE_FLOAT;
            cs.groups[g].voltage = gm.voltage;
        }
    }
}
