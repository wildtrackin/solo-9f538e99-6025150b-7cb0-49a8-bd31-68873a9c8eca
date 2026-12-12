#!/usr/bin/env python3
"""ctypes binding to libcap_probe.so — proves a Python bench can link the
same C ABI the C test bench uses, without any HTTP service.

Usage:
  python3 -I client/cap_probe_ctypes.py [--lib build/libcap_probe.so]
The library path defaults to $CAP_PROBE_LIB or <repo>/build/libcap_probe.so.
"""
import argparse
import ctypes as ct
import os
import sys


class CapGroup(ct.Structure):
    _fields_ = [
        ("electrodes", ct.c_int * 3),
        ("n_electrodes", ct.c_int),
        ("mode", ct.c_int),
        ("voltage", ct.c_double),
    ]


class CapStep(ct.Structure):
    _fields_ = [
        ("groups", CapGroup * 3),
        ("n_groups", ct.c_int),
    ]


class CapOptions(ct.Structure):
    _fields_ = [
        ("coarse_intervals", ct.c_int),
        ("refine_factor", ct.c_int),
        ("cg_tol", ct.c_double),
    ]


class CapStepResult(ct.Structure):
    _fields_ = [
        ("voltage_coarse", ct.c_double * 3),
        ("charge_coarse", ct.c_double * 3),
        ("voltage_fine", ct.c_double * 3),
        ("charge_fine", ct.c_double * 3),
        ("b_voltage_coarse", ct.c_double),
        ("b_voltage_fine", ct.c_double),
        ("skipped", ct.c_int),
        ("state_charge", ct.c_double * 3),
        ("floating_group_q", ct.c_double * 3),
        ("n_floating_groups", ct.c_int),
        ("cg_iters_coarse_total", ct.c_int),
        ("cg_iters_fine_total", ct.c_int),
        ("rel_residual_coarse_max", ct.c_double),
        ("rel_residual_fine_max", ct.c_double),
    ]


def load_lib(path):
    lib = ct.CDLL(path)
    lib.cap_probe_run.argtypes = [
        ct.POINTER(ct.c_int), ct.POINTER(CapStep), ct.c_int,
        ct.POINTER(CapStepResult), ct.c_int, ct.POINTER(CapOptions),
        ct.c_char_p, ct.c_int,
    ]
    lib.cap_probe_run.restype = ct.c_int
    lib.cap_probe_canonical_steps.argtypes = [ct.POINTER(CapStep), ct.POINTER(ct.c_int)]
    lib.cap_probe_canonical_steps.restype = None
    lib.cap_probe_version.restype = ct.c_char_p
    return lib


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    default_lib = os.environ.get("CAP_PROBE_LIB", os.path.join(root, "build", "libcap_probe.so"))
    ap = argparse.ArgumentParser()
    ap.add_argument("--lib", default=default_lib)
    args = ap.parse_args()
    if not os.path.exists(args.lib):
        print(f"library not found: {args.lib} (run make first)", file=sys.stderr)
        return 2
    lib = load_lib(args.lib)
    print("loaded", args.lib, "version", lib.cap_probe_version().decode())

    steps = (CapStep * 3)()
    n = ct.c_int(0)
    lib.cap_probe_canonical_steps(steps, ct.byref(n))
    y = (ct.c_int * 3)(8, 8, 8)
    results = (CapStepResult * n.value)()
    err = ct.create_string_buffer(256)
    rc = lib.cap_probe_run(y, steps, n.value, results, n.value, None, err, 256)
    if rc != 0:
        print("cap_probe_run failed:", err.value.decode())
        return 1
    anchors = [0.932, 1.631, -0.493]
    expect_skip = [0, 1, 0]
    ok_all = True
    for k in range(n.value):
        r = results[k]
        err_v = r.b_voltage_fine - anchors[k]
        ok = abs(err_v) <= 0.005 and r.skipped == expect_skip[k]
        ok_all &= ok
        print(f"step {k+1}: B_fine={r.b_voltage_fine:+.6f} "
              f"err={err_v:+.6f} skipped={r.skipped} [{'PASS' if ok else 'FAIL'}]")
    drift = abs(results[2].floating_group_q[0] - results[0].charge_coarse[1])
    print(f"retention drift={drift:.3e} [{'PASS' if drift <= 1e-7 else 'FAIL'}]")
    ok_all &= drift <= 1e-7
    print("CTYPES FFI CHECK", "PASSED" if ok_all else "FAILED")
    return 0 if ok_all else 1


if __name__ == "__main__":
    raise SystemExit(main())
