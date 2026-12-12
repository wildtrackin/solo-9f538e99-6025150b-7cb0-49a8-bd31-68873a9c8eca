#!/usr/bin/env python3
"""Assert the canonical 3-step results in a cap_probe HTTP/JSON response.

Usage: python3 -I scripts/assert_canonical.py response.json [verdict.json]
Checks the three fine-grid B readings against 0.932 / 1.631 / -0.493 V
(5 mV), the skip pattern [pass, skip, pass], and the <=1e-7 charge
retention across the skipped step.
"""
import json
import sys

ANCHORS = [0.932, 1.631, -0.493]
TOL = 0.005
EXPECT_SKIP = [False, True, False]
CHARGE_TOL = 1e-7


def main() -> int:
    if len(sys.argv) < 2:
        print("usage: assert_canonical.py response.json [verdict.json]", file=sys.stderr)
        return 2
    with open(sys.argv[1], "r", encoding="utf-8") as fh:
        data = json.load(fh)
    steps = data.get("steps", [])
    checks = []

    def add(name, ok, detail):
        checks.append({"name": name, "pass": bool(ok), "detail": detail})

    add("step_count_3", len(steps) == 3, f"got {len(steps)} steps")
    if len(steps) == 3:
        for k, st in enumerate(steps):
            bf = float(st["b_voltage_fine"])
            err = bf - ANCHORS[k]
            add(f"anchor_step_{k+1}", abs(err) <= TOL,
                f"B_fine={bf:.9f} expected={ANCHORS[k]:+.3f} err={err:+.6f} V")
            add(f"skip_pattern_step_{k+1}", bool(st.get("skipped")) == EXPECT_SKIP[k],
                f"skipped={st.get('skipped')} expected={EXPECT_SKIP[k]}")
        q1b = float(steps[0]["charge_coarse"][1])
        q3float = float(steps[2].get("floating_group_q", [None])[0])
        drift = abs(q3float - q1b)
        add("step3_floating_Q_equals_step1_qB", drift <= CHARGE_TOL,
            f"Q_B(step3)={q3float:.12f} qB(step1)={q1b:.12f} drift={drift:.3e}")
        s1 = steps[0]["state_charge"]
        s2 = steps[1]["state_charge"]
        hold = max(abs(float(a) - float(b)) for a, b in zip(s1, s2))
        add("skipped_step2_holds_state", hold <= CHARGE_TOL,
            f"max state drift across skip={hold:.3e}")
        commit1 = max(abs(float(a) - float(b)) for a, b in
                      zip(steps[0]["state_charge"], steps[0]["charge_coarse"]))
        add("passed_step_commits_returned_charges", commit1 <= CHARGE_TOL,
            f"commit drift step1={commit1:.3e}")

    passed = all(c["pass"] for c in checks)
    verdict = {"passed": passed, "checks": checks}
    text = json.dumps(verdict, indent=2, ensure_ascii=False)
    print(text)
    if len(sys.argv) >= 3:
        with open(sys.argv[2], "w", encoding="utf-8") as fh:
            fh.write(text + "\n")
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
