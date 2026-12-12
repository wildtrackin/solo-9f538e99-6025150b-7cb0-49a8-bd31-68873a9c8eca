#!/usr/bin/env python3
"""Stdlib HTTP client for the cap_probe service.

Examples:
  python3 client/cap_probe_client.py --url http://127.0.0.1:8080 \
      --request examples/canonical_request.json
  python3 client/cap_probe_client.py --canonical
"""
import argparse
import json
import sys
import urllib.request


def canonical_payload():
    return {
        "y": [8, 8, 8],
        "grid": {"coarse_intervals": 128, "refine_factor": 2},
        "steps": [
            {"groups": [
                {"electrodes": ["A", "B"], "mode": "float"},
                {"electrodes": ["C"], "mode": "voltage", "voltage": 3.0}]},
            {"groups": [
                {"electrodes": ["B", "C"], "mode": "float"},
                {"electrodes": ["A"], "mode": "voltage", "voltage": 0.0}]},
            {"groups": [
                {"electrodes": ["B"], "mode": "float"},
                {"electrodes": ["A"], "mode": "voltage", "voltage": 0.0},
                {"electrodes": ["C"], "mode": "voltage", "voltage": 0.0}]},
        ],
    }


def solve(base_url, payload, timeout=120):
    body = json.dumps(payload).encode("utf-8")
    req = urllib.request.Request(
        base_url.rstrip("/") + "/api/v1/solve", data=body,
        headers={"Content-Type": "application/json"}, method="POST")
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", default="http://127.0.0.1:8080")
    ap.add_argument("--request", help="JSON request file; default is the canonical payload")
    ap.add_argument("--canonical", action="store_true", help="use built-in canonical payload")
    args = ap.parse_args()
    if args.request:
        with open(args.request, "r", encoding="utf-8") as fh:
            payload = json.load(fh)
    else:
        payload = canonical_payload()
    try:
        result = solve(args.url, payload)
    except Exception as exc:  # noqa: BLE001
        print(f"request failed: {exc}", file=sys.stderr)
        return 1
    for step in result.get("steps", []):
        print(f"step {step['index']}: skipped={step['skipped']} "
              f"B_coarse={step['b_voltage_coarse']:+.6f} V "
              f"B_fine={step['b_voltage_fine']:+.6f} V")
        print("   V:", [round(e["voltage"], 6) for e in step["electrodes"]],
              " q:", [round(e["charge"], 6) for e in step["electrodes"]])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
