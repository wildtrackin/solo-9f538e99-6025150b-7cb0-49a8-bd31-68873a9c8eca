// cap_probe_service.cpp — HTTP front-end for libcap_probe.
//
// Endpoints (JSON):
//   GET  /healthz                 liveness
//   GET  /                        short API description
//   POST /api/v1/solve            full trial sequence (also /solve, /api/solve)
//   POST /canonical               built-in y=8 canonical 3-step demonstration
//
// POST /api/v1/solve request:
//   {
//     "y": [8, 8, 8],                 // center y of A,B,C, integers 3..13
//     "grid": {"coarse_intervals": 128, "refine_factor": 2},  // optional
//     "steps": [
//       {"groups": [
//          {"electrodes": ["A","B"], "mode": "float"},
//          {"electrodes": ["C"], "mode": "voltage", "voltage": 3}
//       ]},
//       ... 1..32 steps
//     ]
//   }
// Aliases are accepted (members/ids, floating bool, v/value, numeric ids,
// and a compact DSL string such as "AB;C=3" per step).
#include "cap_probe/cap_probe.hpp"
#include "json_min.hpp"
#include "http.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace capprobe;
using jsonmin::Value;

namespace {

std::string lower_copy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string trim_copy(std::string s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
bool is_ground_word(const std::string& raw) {
    std::string t = lower_copy(trim_copy(raw));
    return t == "0" || t.find("ground") != std::string::npos ||
           t.find("gnd") != std::string::npos || t.find("earth") != std::string::npos;
}

int electrode_id_from_string(const std::string& raw, std::string& err) {
    std::string s = trim_copy(raw);
    if (!s.empty() && (s[0] == '0' || s[0] == '1' || s[0] == '2') && s.size() == 1)
        return s[0] - '0';
    for (char c : s) {
        char u = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (u == 'A') return 0;
        if (u == 'B') return 1;
        if (u == 'C') return 2;
    }
    err = "cannot parse electrode id from '" + raw + "' (use A/B/C or 0/1/2)";
    return -1;
}

std::vector<int> parse_electrodes(const Value& ev, std::string& err) {
    std::vector<int> ids;
    if (ev.type == Value::Array) {
        for (const Value& item : ev.array) {
            if (item.type == Value::Number) {
                int id = item.as_int(-1);
                if (id < 0 || id > 2) { err = "electrode id out of range"; return {}; }
                ids.push_back(id);
            } else if (item.type == Value::String) {
                int id = electrode_id_from_string(item.string, err);
                if (!err.empty()) return {};
                ids.push_back(id);
            } else { err = "bad electrode entry"; return {}; }
        }
    } else if (ev.type == Value::String) {
        // A compact letter run such as "AB".
        for (char c : ev.string) {
            char u = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            if (u == 'A' || u == 'B' || u == 'C') ids.push_back(u - 'A');
        }
        if (ids.empty()) { err = "empty electrode list"; return {}; }
    } else if (ev.type == Value::Number) {
        ids.push_back(ev.as_int(-1));
    } else {
        err = "electrodes must be an array";
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

void classify_mode(const std::string& raw, bool& is_float, bool& is_voltage) {
    std::string t = lower_copy(trim_copy(raw));
    if (t.find("float") != std::string::npos || t.find("open") != std::string::npos ||
        t.find("isolat") != std::string::npos || t == "f" || t == "0")
        is_float = true;
    if (t.find("volt") != std::string::npos || t.find("source") != std::string::npos ||
        t.find("fixed") != std::string::npos || t.find("ground") != std::string::npos ||
        t.find("gnd") != std::string::npos || t == "v" || t == "1")
        is_voltage = true;
}

GroupSpec parse_group(const Value& gv, std::string& err) {
    GroupSpec g;
    const Value* ev = gv.find("electrodes");
    if (!ev) ev = gv.find("members");
    if (!ev) ev = gv.find("ids");
    if (!ev) ev = gv.find("electrode");
    if (!ev) { err = "group missing 'electrodes'"; return g; }
    g.electrodes = parse_electrodes(*ev, err);
    if (!err.empty()) return g;

    bool mode_float = false, mode_volt = false;
    for (const char* key : {"mode", "connection", "type", "kind", "state"}) {
        if (const Value* mv = gv.find(key); mv && mv->type == Value::String)
            classify_mode(mv->string, mode_float, mode_volt);
    }
    if (const Value* b = gv.find("floating"); b && b->type == Value::Bool && b->boolean)
        mode_float = true;
    if (const Value* b = gv.find("float"); b && b->type == Value::Bool && b->boolean)
        mode_float = true;

    bool have_v = false;
    double v = 0.0;
    for (const char* key : {"voltage", "v", "value", "source_voltage", "source"}) {
        if (const Value* nv = gv.find(key)) {
            if (nv->type == Value::Number) { v = nv->number; have_v = true; }
            else if (nv->type == Value::String) {
                std::string t = trim_copy(nv->string);
                if (is_ground_word(t)) { v = 0.0; have_v = true; }
                else {
                    try { size_t used = 0; v = std::stod(t, &used); have_v = true; }
                    catch (...) { /* ignore */ }
                }
            }
        }
    }
    if (mode_volt || (have_v && !mode_float)) {
        g.mode = GroupMode::Voltage;
        g.voltage = have_v ? v : 0.0;  // "ground"/"gnd" mode without value => 0 V
    } else {
        g.mode = GroupMode::Float;
    }
    return g;
}

// Compact DSL: one step string, groups separated by ';', e.g. "AB;C=3"
// or "BC;A=0" or "B;A=0;C=0".  A bare letter run is floating.
StepSpec parse_dsl_step(const std::string& text, std::string& err) {
    StepSpec step;
    size_t start = 0;
    while (start <= text.size()) {
        size_t semi = text.find(';', start);
        std::string token = trim_copy(text.substr(start, semi == std::string::npos ? std::string::npos
                                                                                    : semi - start));
        if (!token.empty()) {
            GroupSpec g;
            size_t sep = token.find_first_of("=:");
            std::string letters = (sep == std::string::npos) ? token : token.substr(0, sep);
            for (char c : letters) {
                char u = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                if (u == 'A' || u == 'B' || u == 'C') g.electrodes.push_back(u - 'A');
            }
            if (g.electrodes.empty()) { err = "DSL token has no electrode: " + token; return step; }
            if (sep == std::string::npos) {
                g.mode = GroupMode::Float;
            } else {
                std::string rhs = trim_copy(token.substr(sep + 1));
                if (is_ground_word(rhs)) {
                    g.mode = GroupMode::Voltage; g.voltage = 0.0;
                } else {
                    try { g.voltage = std::stod(rhs); }
                    catch (...) { err = "bad DSL voltage: " + rhs; return step; }
                    g.mode = GroupMode::Voltage;
                }
            }
            step.groups.push_back(std::move(g));
        }
        if (semi == std::string::npos) break;
        start = semi + 1;
    }
    if (step.groups.empty()) err = "empty DSL step";
    return step;
}

StepSpec parse_step(const Value& sv, std::string& err) {
    if (sv.type == Value::String) return parse_dsl_step(sv.string, err);
    StepSpec step;
    // A step may itself be an array of group objects / DSL strings.
    if (sv.type == Value::Array) {
        for (const Value& gitem : sv.array) {
            if (gitem.type == Value::String) {
                StepSpec dsl = parse_dsl_step(gitem.string, err);
                if (!err.empty()) return step;
                for (auto& g : dsl.groups) step.groups.push_back(std::move(g));
            } else {
                step.groups.push_back(parse_group(gitem, err));
                if (!err.empty()) return step;
            }
        }
        return step;
    }
    if (sv.type != Value::Object) { err = "step must be an object, string or array"; return step; }
    const Value* gv = sv.find("groups");
    if (!gv) gv = sv.find("wiring");
    if (gv && gv->type == Value::Array) {
        for (const Value& gitem : gv->array) {
            if (gitem.type == Value::String) {
                StepSpec dsl = parse_dsl_step(gitem.string, err);
                if (!err.empty()) return step;
                for (auto& g : dsl.groups) step.groups.push_back(std::move(g));
            } else {
                step.groups.push_back(parse_group(gitem, err));
                if (!err.empty()) return step;
            }
        }
    } else if (sv.find("electrodes") || sv.find("members")) {
        step.groups.push_back(parse_group(sv, err));
    } else {
        // Flat wiring map: {"AB": "float", "C": 3} or {"BC": {"voltage": 0}}.
        for (const auto& kv : sv.object) {
            GroupSpec g;
            for (char c : kv.first) {
                char u = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                if (u == 'A' || u == 'B' || u == 'C') g.electrodes.push_back(u - 'A');
            }
            if (g.electrodes.empty()) continue;  // ignore unrelated metadata keys
            const Value& val = kv.second;
            if (val.type == Value::String) {
                bool f = false, v = false;
                classify_mode(val.string, f, v);
                std::string t = lower_copy(trim_copy(val.string));
                if (v && !f) {
                    g.mode = GroupMode::Voltage;
                    if (is_ground_word(val.string)) g.voltage = 0.0;
                    else { try { g.voltage = std::stod(trim_copy(val.string)); }
                            catch (...) { g.mode = GroupMode::Float; } }
                } else g.mode = GroupMode::Float;
            } else if (val.type == Value::Number) {
                g.mode = GroupMode::Voltage; g.voltage = val.number;
            } else if (val.type == Value::Object) {
                // e.g. {"BC": {"mode": "voltage", "voltage": 0}} — members
                // come from the map key; the value only carries connection data.
                if (const Value* mv = val.find("mode"); mv && mv->type == Value::String) {
                    bool f = false, v = false;
                    classify_mode(mv->string, f, v);
                    g.mode = (v && !f) ? GroupMode::Voltage : GroupMode::Float;
                }
                if (const Value* nv = val.find("voltage"); nv && nv->type == Value::Number) {
                    g.mode = GroupMode::Voltage;
                    g.voltage = nv->number;
                }
                if (const Value* b = val.find("floating"); b && b->type == Value::Bool && b->boolean)
                    g.mode = GroupMode::Float;
            } else {
                err = "unsupported wiring value for " + kv.first;
                return step;
            }
            step.groups.push_back(std::move(g));
        }
        if (step.groups.empty()) err = "step must contain a 'groups' array or wiring map";
    }
    return step;
}

bool parse_request(const std::string& body, std::array<int, 3>& y,
                   std::vector<StepSpec>& steps, GridConfig& cfg,
                   int& http_code, std::string& err) {
    std::string perr;
    Value root = jsonmin::parse(body, &perr);
    if (!perr.empty()) { http_code = 400; err = "invalid JSON: " + perr; return false; }
    if (root.type != Value::Object) { http_code = 400; err = "request must be a JSON object"; return false; }

    if (const Value* yv = root.find("y"); yv && yv->type == Value::Array && yv->array.size() == 3) {
        for (int e = 0; e < 3; ++e) {
            const Value& xv = yv->array[e];
            if (xv.type != Value::Number || std::fabs(xv.number - std::lround(xv.number)) > 1e-9) {
                http_code = 400; err = "'y' must contain three integers"; return false;
            }
            y[e] = static_cast<int>(std::lround(xv.number));
        }
    } else {
        const char* yarr_keys[] = {"ys", "centers_y", "y_centers", "center_y", "y_coordinates"};
        const Value* yv2 = nullptr;
        for (const char* k : yarr_keys) { yv2 = root.find(k); if (yv2 && yv2->type == Value::Array && yv2->array.size() == 3) break; yv2 = nullptr; }
        if (yv2) {
            for (int e = 0; e < 3; ++e) {
                if (yv2->array[e].type != Value::Number) { http_code = 400; err = "y centers must be numbers"; return false; }
                y[e] = yv2->array[e].as_int();
            }
        } else {
            int got = 0;
            const char* names[3] = {"yA", "yB", "yC"};
            for (int e = 0; e < 3; ++e) {
                if (const Value* xv = root.find(names[e]); xv && xv->type == Value::Number) {
                    y[e] = xv->as_int(); ++got;
                } else y[e] = 8;  // only used if all three absent -> validate fails clearly
            }
            if (got != 3) { http_code = 400; err = "missing 'y' array [yA,yB,yC]"; return false; }
        }
    }

    if (const Value* g = root.find("grid"); g && g->type == Value::Object) {
        const Value* n = g->find("coarse_intervals");
        if (!n) n = g->find("coarse");
        if (!n) n = g->find("base_intervals");
        if (n && n->type == Value::Number) cfg.coarse_intervals = n->as_int();
        if (const Value* nf = g->find("fine_intervals"); nf && nf->type == Value::Number)
            cfg.refine_factor = std::max(1, static_cast<int>(std::lround(nf->number / cfg.coarse_intervals)));
        if (const Value* rf = g->find("refine_factor"); rf && rf->type == Value::Number)
            cfg.refine_factor = rf->as_int();
        if (const Value* ct = g->find("cg_tol"); ct && ct->type == Value::Number) cfg.cg_tol = ct->number;
    }
    if (const Value* n = root.find("coarse_intervals"); n && n->type == Value::Number)
        cfg.coarse_intervals = n->as_int();
    if (auto cerr = cfg.validate(); !cerr.empty()) { http_code = 400; err = cerr; return false; }

    const Value* sv = root.find("steps");
    if (!sv) sv = root.find("sequence");
    if (!sv) sv = root.find("actions");
    if (!sv) sv = root.find("step_list");
    if (!sv) sv = root.find("wiring_steps");
    if (!sv || sv->type != Value::Array) { http_code = 400; err = "missing 'steps' array"; return false; }
    if (sv->array.size() < 1 || sv->array.size() > kMaxSteps) {
        http_code = 400; err = "steps must contain 1..32 entries"; return false;
    }
    steps.clear();
    for (size_t i = 0; i < sv->array.size(); ++i) {
        std::string serr;
        StepSpec s = parse_step(sv->array[i], serr);
        if (!serr.empty()) { http_code = 400; err = "step " + std::to_string(i + 1) + ": " + serr; return false; }
        if (Status vs = validate_step(s); !vs.ok()) { http_code = 400; err = "step " + std::to_string(i + 1) + ": " + vs.message; return false; }
        steps.push_back(std::move(s));
    }
    if (Status vy = validate_y(y); !vy.ok()) { http_code = 400; err = vy.message; return false; }
    return true;
}

Value electrode_json(int e, const std::array<double, 3>& v, const std::array<double, 3>& q) {
    return jsonmin::obj({
        {"name", jsonmin::str(electrode_name(e))},
        {"voltage", jsonmin::num(v[e])},
        {"charge", jsonmin::num(q[e])},
    });
}

Value report_json(const std::array<int, 3>& y, const GridConfig& cfg,
                  const std::vector<StepResult>& rs, bool anchor_check) {
    Value root = jsonmin::obj({
        {"ok", jsonmin::boolean(true)},
        {"tool", jsonmin::str("cap_probe_service")},
        {"version", jsonmin::str(version())},
        {"y", jsonmin::arr({jsonmin::num(y[0]), jsonmin::num(y[1]), jsonmin::num(y[2])})},
        {"grid", jsonmin::obj({
            {"coarse_intervals", jsonmin::num(cfg.coarse_intervals)},
            {"fine_intervals", jsonmin::num(cfg.fine_intervals())},
            {"refine_factor", jsonmin::num(cfg.refine_factor)}})},
        {"gate_voltage_v", jsonmin::num(kGateVoltage)},
    });
    Value steps_j; steps_j.type = Value::Array;
    for (size_t i = 0; i < rs.size(); ++i) {
        const StepResult& r = rs[i];
        Value elems; elems.type = Value::Array;
        for (int e = 0; e < 3; ++e)
            elems.array.push_back(electrode_json(e, r.voltage_coarse, r.charge_coarse));
        Value fq; fq.type = Value::Array;
        for (double q : r.floating_group_q) fq.array.push_back(jsonmin::num(q));
        Value sj = jsonmin::obj({
            {"index", jsonmin::num(static_cast<double>(i + 1))},
            {"skipped", jsonmin::boolean(r.skipped)},
            {"electrodes", std::move(elems)},
            {"voltage_coarse", jsonmin::arr({jsonmin::num(r.voltage_coarse[0]),
                                             jsonmin::num(r.voltage_coarse[1]),
                                             jsonmin::num(r.voltage_coarse[2])})},
            {"charge_coarse", jsonmin::arr({jsonmin::num(r.charge_coarse[0]),
                                            jsonmin::num(r.charge_coarse[1]),
                                            jsonmin::num(r.charge_coarse[2])})},
            {"voltage_fine", jsonmin::arr({jsonmin::num(r.voltage_fine[0]),
                                           jsonmin::num(r.voltage_fine[1]),
                                           jsonmin::num(r.voltage_fine[2])})},
            {"charge_fine", jsonmin::arr({jsonmin::num(r.charge_fine[0]),
                                          jsonmin::num(r.charge_fine[1]),
                                          jsonmin::num(r.charge_fine[2])})},
            {"b_voltage_coarse", jsonmin::num(r.b_voltage_coarse)},
            {"b_voltage_fine", jsonmin::num(r.b_voltage_fine)},
            {"state_charge", jsonmin::arr({jsonmin::num(r.state_charge[0]),
                                           jsonmin::num(r.state_charge[1]),
                                           jsonmin::num(r.state_charge[2])})},
            {"floating_group_q", std::move(fq)},
        });
        steps_j.array.push_back(std::move(sj));
    }
    root.object.push_back({"steps", std::move(steps_j)});

    if (anchor_check && rs.size() == 3) {
        const auto anchor = canonical_anchor_b_fine();
        Value checks; checks.type = Value::Array;
        bool all = true;
        for (int k = 0; k < 3; ++k) {
            double err = rs[k].b_voltage_fine - anchor[k];
            bool ok = std::fabs(err) <= 0.005;
            all = all && ok;
            checks.array.push_back(jsonmin::obj({
                {"step", jsonmin::num(k + 1)},
                {"expected_b_fine_v", jsonmin::num(anchor[k])},
                {"actual_b_fine_v", jsonmin::num(rs[k].b_voltage_fine)},
                {"abs_error_v", jsonmin::num(std::fabs(err))},
                {"tolerance_v", jsonmin::num(0.005)},
                {"pass", jsonmin::boolean(ok)}}));
        }
        root.object.push_back({"canonical_anchor_check", std::move(checks)});
        root.object.push_back({"canonical_all_pass", jsonmin::boolean(all)});
    }
    return root;
}

httpserv::Response json_response(int code, const Value& v) {
    httpserv::Response r;
    r.status = code;
    r.body = jsonmin::dump(v, true);
    return r;
}

httpserv::Response error_response(int code, const std::string& msg) {
    return json_response(code, jsonmin::obj({{"ok", jsonmin::boolean(false)},
                                             {"error", jsonmin::str(msg)}}));
}

httpserv::Response handle_solve(const httpserv::Request& req, bool canonical) {
    if (req.method == "OPTIONS") {
        httpserv::Response r; r.status = 204; r.body = "";
        return r;
    }
    if (req.method != "POST") return error_response(405, "use POST");

    std::array<int, 3> y{8, 8, 8};
    std::vector<StepSpec> steps;
    GridConfig cfg;
    int http_code = 400;
    std::string err;
    if (canonical) {
        steps = canonical_steps();
        // Optional grid override from an JSON body.
        if (!req.body.empty()) {
            Value root = jsonmin::parse(req.body);
            if (root.type == Value::Object) {
                if (const Value* g = root.find("grid"); g && g->type == Value::Object) {
                    if (const Value* n = g->find("coarse_intervals"); n && n->type == Value::Number)
                        cfg.coarse_intervals = n->as_int();
                    if (const Value* n = g->find("refine_factor"); n && n->type == Value::Number)
                        cfg.refine_factor = n->as_int();
                    if (auto e = cfg.validate(); !e.empty()) return error_response(400, e);
                }
            }
        }
    } else {
        if (!parse_request(req.body, y, steps, cfg, http_code, err))
            return error_response(http_code, err);
    }

    std::vector<StepResult> rs;
    Status st = solve_sequence(y, steps, cfg, rs);
    if (!st.ok()) {
        int code = (st.code == 1 || st.code == 2) ? 400 : 500;
        return error_response(code, st.message);
    }
    return json_response(200, report_json(y, cfg, rs, canonical));
}

}  // namespace

int main(int argc, char** argv) {
    std::string host = "0.0.0.0";
    int port = 8080;
    const char* env_port = std::getenv("PORT");
    if (env_port) port = std::atoi(env_port);
    bool healthcheck = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--port" && i + 1 < argc) port = std::atoi(argv[++i]);
        else if (a == "--host" && i + 1 < argc) host = argv[++i];
        else if (a == "--healthcheck") healthcheck = true;
        else if (a == "--help" || a == "-h") {
            std::cout << "usage: cap_probe_service [--host H] [--port P] [--healthcheck]\n";
            return 0;
        }
    }
    if (healthcheck) {
        bool ok = httpserv::http_get_ok("127.0.0.1", port, "/healthz", 3);
        std::cout << (ok ? "healthcheck ok\n" : "healthcheck failed\n");
        return ok ? 0 : 1;
    }
    httpserv::Handler handler = [](const httpserv::Request& req) -> httpserv::Response {
        if (req.method == "GET" && (req.path == "/healthz" || req.path == "/health")) {
            return json_response(200, jsonmin::obj({
                {"ok", jsonmin::boolean(true)},
                {"status", jsonmin::str("ok")},
                {"service", jsonmin::str("cap_probe_service")},
                {"version", jsonmin::str(version())}}));
        }
        if (req.method == "GET" && (req.path == "/" || req.path == "/index" || req.path == "/api")) {
            return json_response(200, jsonmin::obj({
                {"service", jsonmin::str("cap_probe_service")},
                {"version", jsonmin::str(version())},
                {"endpoints", jsonmin::arr({
                    jsonmin::str("GET  /healthz"),
                    jsonmin::str("POST /api/v1/solve  {y:[yA,yB,yC], steps:[{groups:[...]}]}"),
                    jsonmin::str("POST /canonical     built-in y=8 canonical sequence")})},
                {"contract", jsonmin::str("y integers 3..13; 1..32 steps; group modes float|voltage [-3,3]; "
                                          "fine-grid |B|>1 V marks the step skipped")}}));
        }
        if (req.path == "/api/v1/solve" || req.path == "/solve" || req.path == "/api/solve")
            return handle_solve(req, false);
        if (req.path == "/canonical") return handle_solve(req, true);
        return error_response(404, "unknown path: " + req.path);
    };
    return httpserv::serve(host, port, handler);
}
