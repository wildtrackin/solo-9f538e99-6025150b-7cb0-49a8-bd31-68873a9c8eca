// cap_probe.hpp — C++ API for the 2D capacitive-probe trial solver.
//
// Geometry (all lengths in the problem's normalized units):
//   grounded box [0,16] x [0,16], dielectric permittivity eps = 1, no free charge
//   three square electrodes A/B/C, side 2, edges parallel to the box walls,
//   centers at (4, yA), (8, yB), (12, yC), with yA,yB,yC integers in [3,13].
//
// A session fixes the three y coordinates.  A sequence of <= 32 wiring steps is
// processed one step at a time.  Each step re-groups the electrodes; members of
// a group are shorted (one common potential).  A group is either floating
// (its total charge equals the sum of the member charges of the last passed
// state) or driven by a constant voltage source in [-3,3] V.
//
// Every step is solved on a trial grid and on a grid with twice the resolution.
// If the fine-grid voltage of electrode B is outside [-1,1] V the step is
// marked skipped and the chain continues from the last passed state.
//
// The implementation is a node-centered finite-difference Laplace solver with
// an IC(0)-preconditioned CG basis solve and an exact (for the discrete grid)
// 3x3 capacitance-matrix reduction for the arbitrary groupings.
#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <vector>

namespace capprobe {

inline constexpr double kBoxSize = 16.0;
inline constexpr double kEps = 1.0;            // dielectric constant
inline constexpr double kElectrodeSide = 2.0;
inline constexpr double kElectrodeHalf = kElectrodeSide / 2.0;
inline constexpr std::array<double, 3> kCenterX = {4.0, 8.0, 12.0};
inline constexpr int kYMin = 3;
inline constexpr int kYMax = 13;
inline constexpr int kMaxSteps = 32;
inline constexpr int kMaxGroups = 3;
inline constexpr double kGateVoltage = 1.0;    // |V_B| > 1 V on fine grid => skip
inline constexpr double kSourceMin = -3.0;
inline constexpr double kSourceMax = 3.0;
inline constexpr double kChargeRetentionTol = 1e-7;

inline constexpr int kDefaultCoarseIntervals = 128;  // h = 16/128 = 0.125
inline constexpr int kDefaultFineIntervals = 256;    // h = 16/256 = 0.0625
// Memory guard: the CSR+IC+CG working set at N=192/384 stays below ~64 MiB
// for the library alone; larger grids are rejected rather than risk the cap.
inline constexpr int kMaxCoarseIntervals = 192;

struct GridConfig {
    int coarse_intervals = kDefaultCoarseIntervals;
    int refine_factor = 2;                 // fine intervals = coarse * factor
    double cg_tol = 1e-11;                 // relative CG residual
    int cg_max_iter = 4000;

    // Returns an empty string when the configuration is usable.
    std::string validate() const;
    int fine_intervals() const { return coarse_intervals * refine_factor; }
};

enum class GroupMode {
    Float = 0,    // group is isolated; charge constraint from carried state
    Voltage = 1   // group tied to a constant voltage source
};

struct GroupSpec {
    std::vector<int> electrodes;          // subset of {0=A,1=B,2=C}
    GroupMode mode = GroupMode::Float;
    double voltage = 0.0;                  // used when mode == Voltage
};

struct StepSpec {
    std::vector<GroupSpec> groups;         // disjoint cover of {0,1,2}
};

struct BasisStats {
    int intervals = 0;
    int cg_iters[3] = {0, 0, 0};
    double rel_residual[3] = {0.0, 0.0, 0.0};
};

// Discrete capacitance matrix: C[e][f] is the charge per unit length on
// electrode e when electrode f is held at 1 V and the other electrodes (and
// the box wall) are at 0 V.  For the symmetric FD operator C is reciprocal.
struct CapModel {
    int intervals = 0;
    std::array<std::array<double, 3>, 3> C{};
    BasisStats stats;
};

struct ModelPair {
    CapModel coarse;   // "trial" grid
    CapModel fine;     // refined grid (default 2x resolution)
};

struct Status {
    int code = 0;                 // 0 = ok
    std::string message;
    bool ok() const { return code == 0; }
    static Status success() { return Status{0, ""}; }
    static Status error(int code_, std::string msg) { return Status{code_, std::move(msg)}; }
};

// Build the coarse+fine capacitance models for fixed y coordinates.
Status build_models(const std::array<int, 3>& y, const GridConfig& cfg, ModelPair& out);

// One step result.  voltage_*/charge_* without the fine suffix are the trial
// (coarse-grid) quantities requested by the specification; the fine arrays
// are the refined-grid counterparts.  b_voltage_* are electrode B readings.
struct StepResult {
    std::array<double, 3> voltage_coarse{0.0, 0.0, 0.0};
    std::array<double, 3> charge_coarse{0.0, 0.0, 0.0};
    std::array<double, 3> voltage_fine{0.0, 0.0, 0.0};
    std::array<double, 3> charge_fine{0.0, 0.0, 0.0};
    double b_voltage_coarse = 0.0;
    double b_voltage_fine = 0.0;
    bool skipped = false;                 // fine |V_B| > kGateVoltage
    // Committed per-electrode charge state after this step (unchanged when
    // the step is skipped; initially the all-grounded state, i.e. zeros).
    std::array<double, 3> state_charge{0.0, 0.0, 0.0};
    // Prescribed floating-group total charges actually applied, group order.
    std::vector<double> floating_group_q;
};

// Stateful skip-aware chain over a fixed ModelPair.
class Chain {
public:
    explicit Chain(const ModelPair& models) : models_(models) {}

    // Applies one wiring step using the last passed state.  On validation or
    // solver failure st is set and the chain state is left unchanged.
    StepResult apply(const StepSpec& step, Status& st);

    const std::array<double, 3>& state_charge() const { return state_charge_; }
    void reset() { state_charge_.fill(0.0); }

private:
    const ModelPair& models_;
    std::array<double, 3> state_charge_{0.0, 0.0, 0.0};
};

// Convenience: validate + build models + run the whole 1..32 step sequence.
Status solve_sequence(const std::array<int, 3>& y,
                      const std::vector<StepSpec>& steps,
                      const GridConfig& cfg,
                      std::vector<StepResult>& results);

// Validation helpers (also used by the HTTP/JSON and C layers).
Status validate_y(const std::array<int, 3>& y);
Status validate_step(const StepSpec& step);
Status validate_steps(const std::vector<StepSpec>& steps);

// The documented canonical sequence at y = (8,8,8):
//   1) A+B shorted, floating (initial charge 0); C at +3 V.
//   2) B+C shorted, floating (Q = q_B(step1)+q_C(step1)); A grounded.
//      Fine B ~= 1.631 V > 1 V -> this step is skipped.
//   3) B alone floating (keeps q_B from the last passed state = step 1);
//      A and C grounded.
std::vector<StepSpec> canonical_steps();
std::array<double, 3> canonical_anchor_b_fine();  // {0.932, 1.631, -0.493}

const char* version();

// Human-readable electrode names.
const char* electrode_name(int e);

}  // namespace capprobe
