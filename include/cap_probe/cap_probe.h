/*
 * cap_probe.h — stable C ABI for the capacitive-probe trial solver.
 *
 * A C or C++ test bench can link libcap_probe.a / libcap_probe.so and drive
 * the full 1..32 step skip-aware sequence with cap_probe_run(), or use the
 * incremental session API cap_session_create()/cap_session_step().
 *
 * All returned voltages are in volts and charges are per unit length in the
 * problem's normalized units (box 16x16, permittivity 1).  The fine-grid B
 * voltage is the gate quantity: when |V_B_fine| > 1 V the step is marked
 * skipped and the chain continues from the last passed state.
 *
 * The C++ API (include/cap_probe/cap_probe.hpp) offers the same functionality
 * with idiomatic types.
 */
#ifndef CAP_PROBE_H
#define CAP_PROBE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CAP_PROBE_VERSION "1.0.0"
#define CAP_PROBE_MAX_ELECTRODES 3
#define CAP_PROBE_MAX_GROUPS 3
#define CAP_PROBE_MAX_STEPS 32
#define CAP_PROBE_GATE_V 1.0

typedef enum cap_group_mode {
    CAP_PROBE_FLOAT = 0,   /* group isolated; charge = carried member sum */
    CAP_PROBE_VOLTAGE = 1  /* group tied to a constant source in [-3, 3] V */
} cap_group_mode_t;

typedef struct cap_group {
    int electrodes[CAP_PROBE_MAX_ELECTRODES]; /* electrode ids 0=A,1=B,2=C */
    int n_electrodes;                        /* 1..3 */
    int mode;                                /* cap_group_mode_t */
    double voltage;                           /* CAP_PROBE_VOLTAGE only */
} cap_group_t;

typedef struct cap_step {
    cap_group_t groups[CAP_PROBE_MAX_GROUPS];
    int n_groups;                            /* 1..3 */
} cap_step_t;

typedef struct cap_options {
    int coarse_intervals;   /* 0 -> default 128 (h=0.125) */
    int refine_factor;      /* 0 -> 2 (fine intervals = coarse*factor) */
    double cg_tol;          /* 0 -> 1e-11 */
} cap_options_t;

typedef struct cap_step_result {
    double voltage_coarse[CAP_PROBE_MAX_ELECTRODES]; /* trial-grid V per A,B,C */
    double charge_coarse[CAP_PROBE_MAX_ELECTRODES]; /* trial-grid q per unit length */
    double voltage_fine[CAP_PROBE_MAX_ELECTRODES];
    double charge_fine[CAP_PROBE_MAX_ELECTRODES];
    double b_voltage_coarse;
    double b_voltage_fine;
    int skipped;                 /* 1 when fine |V_B| > 1 V */
    double state_charge[CAP_PROBE_MAX_ELECTRODES]; /* committed state after step */
    double floating_group_q[CAP_PROBE_MAX_GROUPS]; /* applied floating Q, group order */
    int n_floating_groups;
    int cg_iters_coarse_total;   /* sum of basis CG iterations (3 basis solves) */
    int cg_iters_fine_total;
    double rel_residual_coarse_max;
    double rel_residual_fine_max;
} cap_step_result_t;

/*
 * Run a complete sequence for fixed y coordinates.
 *   y[0..2]      : center y of A,B,C, integers in [3,13]
 *   steps/n_steps: 1..32 wiring steps
 *   results      : caller array of at least n_steps cap_step_result_t
 *   opt          : NULL for defaults
 *   err/err_len  : optional human-readable error buffer
 * Returns 0 on success, nonzero on validation/solver failure.
 */
int cap_probe_run(const int y[CAP_PROBE_MAX_ELECTRODES],
                  const cap_step_t* steps, int n_steps,
                  cap_step_result_t* results, int result_cap,
                  const cap_options_t* opt,
                  char* err, int err_len);

/* Incremental stateful session: build the grid models once for a y triple. */
typedef struct cap_session cap_session_t;

cap_session_t* cap_session_create(const int y[CAP_PROBE_MAX_ELECTRODES],
                                   const cap_options_t* opt,
                                   char* err, int err_len);

/* Apply one step; fills *out. Returns 0 on success. The session owns the
 * skip/continue charge state. */
int cap_session_step(cap_session_t* session, const cap_step_t* step,
                     cap_step_result_t* out);

void cap_session_destroy(cap_session_t* session);

const char* cap_probe_version(void);

/* Fill a cap_step_t with the documented canonical 3-step sequence at y=8.
 * The returned steps are owned by the caller (plain POD). */
void cap_probe_canonical_steps(cap_step_t out_steps[CAP_PROBE_MAX_STEPS], int* n_steps);

#ifdef __cplusplus
}
#endif

#endif /* CAP_PROBE_H */
