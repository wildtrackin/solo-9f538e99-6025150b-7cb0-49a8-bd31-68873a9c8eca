/*
 * link_check.c — a pure-C test bench that links libcap_probe and drives the
 * documented canonical 3-step sequence through the C ABI.  Build with the
 * Makefile target `linkcheck` or, e.g.:
 *   gcc -std=c99 -Iinclude examples/link_check.c -Lbuild -lcap_probe \
 *       -Wl,-rpath,'$ORIGIN/../build' -o /tmp/link_check
 */
#include "cap_probe/cap_probe.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static cap_group_t make_group(const int* ids, int n, int mode, double voltage) {
    cap_group_t g;
    memset(&g, 0, sizeof(g));
    g.n_electrodes = n;
    for (int i = 0; i < n && i < CAP_PROBE_MAX_ELECTRODES; ++i) g.electrodes[i] = ids[i];
    g.mode = mode;
    g.voltage = voltage;
    return g;
}

int main(void) {
    const int y[3] = {8, 8, 8};
    cap_step_t steps[CAP_PROBE_MAX_STEPS];
    memset(steps, 0, sizeof(steps));

    const int ab[2] = {0, 1};
    const int c[1] = {2};
    const int bc[2] = {1, 2};
    const int a[1] = {0};
    const int b[1] = {1};

    steps[0].n_groups = 2;
    steps[0].groups[0] = make_group(ab, 2, CAP_PROBE_FLOAT, 0.0);
    steps[0].groups[1] = make_group(c, 1, CAP_PROBE_VOLTAGE, 3.0);

    steps[1].n_groups = 2;
    steps[1].groups[0] = make_group(bc, 2, CAP_PROBE_FLOAT, 0.0);
    steps[1].groups[1] = make_group(a, 1, CAP_PROBE_VOLTAGE, 0.0);

    steps[2].n_groups = 3;
    steps[2].groups[0] = make_group(b, 1, CAP_PROBE_FLOAT, 0.0);
    steps[2].groups[1] = make_group(a, 1, CAP_PROBE_VOLTAGE, 0.0);
    steps[2].groups[2] = make_group(c, 1, CAP_PROBE_VOLTAGE, 0.0);

    cap_step_result_t results[3];
    char err[256] = {0};
    int rc = cap_probe_run(y, steps, 3, results, 3, NULL, err, sizeof(err));
    if (rc != 0) {
        printf("cap_probe_run failed rc=%d: %s\n", rc, err);
        return 2;
    }
    const double anchor[3] = {0.932, 1.631, -0.493};
    const int expect_skip[3] = {0, 1, 0};
    int fail = 0;
    printf("C link check via %s\n", cap_probe_version());
    for (int k = 0; k < 3; ++k) {
        double e = results[k].b_voltage_fine - anchor[k];
        int ok = fabs(e) <= 0.005 && results[k].skipped == expect_skip[k];
        printf("step %d: B_fine=%+.6f expected=%+.3f err=%+.6f skip=%d (expect %d) [%s]\n",
               k + 1, results[k].b_voltage_fine, anchor[k], e, results[k].skipped,
               expect_skip[k], ok ? "PASS" : "FAIL");
        if (!ok) fail = 1;
    }
    /* Retention across the skipped step: step3 floating Q must equal step1 qB. */
    double q3 = results[2].floating_group_q[0];
    double drift = fabs(q3 - results[0].charge_coarse[1]);
    printf("retention drift step3-QB vs step1-qB = %.3e [%s]\n", drift,
           drift <= 1e-7 ? "PASS" : "FAIL");
    if (drift > 1e-7) fail = 1;
    printf(fail ? "C LINK CHECK FAILED\n" : "C LINK CHECK PASSED\n");
    return fail;
}
