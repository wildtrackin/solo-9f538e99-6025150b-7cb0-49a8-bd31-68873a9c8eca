#!/usr/bin/env python3
"""Broad API robustness sweep for cap_probe_service.

Runs:
  * the canonical 3-step sequence for every y triple (yA=yB=yC in 3..13 and
    a few asymmetric triples), recording fine B and skip flags;
  * a seeded 32-step random wiring sequence at y=(8,8,8), plus boundary y
    triples, checking response integrity and charge-state bookkeeping.

Writes a JSON report and a Markdown table into --output-dir
(default: $SOLO_CHECK_OUTPUT_DIR/stress or /tmp/solo-stress.XXXXXX).
"""
import argparse
import json
import os
import random
import sys
import tempfile
import time
import urllib.request


def post(url, payload, timeout=300):
    body = json.dumps(payload).encode("utf-8")
    req = urllib.request.Request(url + "/api/v1/solve", data=body,
                                 headers={"Content-Type": "application/json"}, method="POST")
    t0 = time.time()
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        data = json.loads(resp.read().decode("utf-8"))
    return data, time.time() - t0


def canonical_payload(y):
    return {
        "y": list(y),
        "steps": [
            {"groups": [{"electrodes": ["A", "B"], "mode": "float"},
                        {"electrodes": ["C"], "mode": "voltage", "voltage": 3.0}]},
            {"groups": [{"electrodes": ["B", "C"], "mode": "float"},
                        {"electrodes": ["A"], "mode": "voltage", "voltage": 0.0}]},
            {"groups": [{"electrodes": ["B"], "mode": "float"},
                        {"electrodes": ["A"], "mode": "voltage", "voltage": 0.0},
                        {"electrodes": ["C"], "mode": "voltage", "voltage": 0.0}]},
        ],
    }


def random_step(rng):
    """Random valid regrouping: partition A,B,C into 1..3 groups."""
    elems = ["A", "B", "C"]
    rng.shuffle(elems)
    cuts = sorted(rng.sample(range(1, 3), rng.randint(0, 2)))
    bounds = [0] + cuts + [3]
    groups = []
    for lo, hi in zip(bounds[:-1], bounds[1:]):
        members = elems[lo:hi]
        if rng.random() < 0.55:
            groups.append({"electrodes": members, "mode": "float"})
        else:
            v = round(rng.uniform(-3.0, 3.0), 3)
            groups.append({"electrodes": members, "mode": "voltage", "voltage": v})
    return {"groups": groups}


def check_bookkeeping(data):
    """Verify the response's state transitions match the skip/commit rules."""
    steps = data["steps"]
    state = [0.0, 0.0, 0.0]
    errs = []
    for st in steps:
        q = st["charge_coarse"]
        if st["skipped"]:
            if max(abs(a - b) for a, b in zip(st["state_charge"], state)) > 1e-7:
                errs.append(f"step {st['index']}: skipped but state changed")
        else:
            if max(abs(a - b) for a, b in zip(st["state_charge"], q)) > 1e-7:
                errs.append(f"step {st['index']}: committed state != returned charge")
            state = list(q)
    return errs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", default=os.environ.get("CAP_PROBE_URL", "http://127.0.0.1:8080"))
    ap.add_argument("--output-dir", default=None)
    args = ap.parse_args()
    out = args.output_dir or os.environ.get("SOLO_CHECK_OUTPUT_DIR") or \
        tempfile.mkdtemp(prefix="solo-stress.")
    out = os.path.join(out, "stress")
    os.makedirs(out, exist_ok=True)

    report = {"url": args.url, "y_sweep": [], "long_sequences": []}

    # 1) y sweep with the canonical sequence.
    ys = [(v, v, v) for v in range(3, 14)] + [(3, 8, 13), (13, 8, 3), (5, 11, 4)]
    for y in ys:
        try:
            data, dt = post(args.url, canonical_payload(y))
            bs = [s["b_voltage_fine"] for s in data["steps"]]
            sk = [s["skipped"] for s in data["steps"]]
            row = {"y": list(y), "elapsed_s": round(dt, 3),
                   "b_fine": [round(b, 6) for b in bs], "skipped": sk}
            report["y_sweep"].append(row)
            print(f"y={list(y)} ({dt:5.2f}s) Bfine={[f'{b:+.3f}' for b in bs]} skip={sk}")
        except Exception as exc:  # noqa: BLE001
            report["y_sweep"].append({"y": list(y), "error": str(exc)})
            print(f"y={list(y)} ERROR {exc}", file=sys.stderr)

    # 2) 32-step seeded random sequences at several y.
    for seed, y in [(20261212, (8, 8, 8)), (42, (3, 8, 13)), (7, (13, 13, 13))]:
        rng = random.Random(seed)
        payload = {"y": list(y), "steps": [random_step(rng) for _ in range(32)]}
        try:
            data, dt = post(args.url, payload)
            errs = check_bookkeeping(data)
            nskip = sum(1 for s in data["steps"] if s["skipped"])
            row = {"seed": seed, "y": list(y), "steps": 32, "elapsed_s": round(dt, 3),
                   "skipped": nskip, "bookkeeping_errors": errs,
                   "final_b_fine": data["steps"][-1]["b_voltage_fine"]}
            report["long_sequences"].append(row)
            print(f"32-step seed={seed} y={list(y)} ({dt:5.2f}s) skipped={nskip} "
                  f"bookkeep_errors={len(errs)} finalB={row['final_b_fine']:+.4f}")
            if errs:
                for e in errs[:5]:
                    print("  ", e, file=sys.stderr)
        except Exception as exc:  # noqa: BLE001
            report["long_sequences"].append({"seed": seed, "y": list(y), "error": str(exc)})
            print(f"32-step seed={seed} ERROR {exc}", file=sys.stderr)

    with open(os.path.join(out, "stress_report.json"), "w", encoding="utf-8") as fh:
        json.dump(report, fh, indent=2, ensure_ascii=False)

    md = ["# cap_probe stress / y-sweep report\n",
          f"service: {args.url}\n", "## canonical sequence across y\n",
          "| yA,yB,yC | B1 fine | B2 fine | B3 fine | skip pattern | elapsed s |",
          "|---|---:|---:|---:|---|---:|"]
    for r in report["y_sweep"]:
        if "error" in r:
            md.append(f"| {r['y']} | ERROR {r['error']} | | | | |")
        else:
            b = r["b_fine"]
            md.append(f"| {r['y']} | {b[0]:+.4f} | {b[1]:+.4f} | {b[2]:+.4f} | "
                      f"{[int(x) for x in r['skipped']]} | {r['elapsed_s']} |")
    md.append("\n## 32-step random sequences\n")
    md.append("| seed | y | skipped | bookkeeping errors | elapsed s |")
    md.append("|---:|---|---:|---:|---:|")
    for r in report["long_sequences"]:
        md.append(f"| {r.get('seed')} | {r.get('y')} | {r.get('skipped')} | "
                 f"{len(r.get('bookkeeping_errors', []))} | {r.get('elapsed_s')} |")
    with open(os.path.join(out, "stress_report.md"), "w", encoding="utf-8") as fh:
        fh.write("\n".join(md) + "\n")
    print("wrote", os.path.join(out, "stress_report.md"))

    bad = [r for r in report["y_sweep"] if "error" in r]
    bad += [r for r in report["long_sequences"] if r.get("error") or r.get("bookkeeping_errors")]
    return 1 if bad else 0


if __name__ == "__main__":
    raise SystemExit(main())
