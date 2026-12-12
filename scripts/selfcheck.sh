#!/usr/bin/env bash
# selfcheck.sh — end-to-end verification for the cap_probe deliverable.
#
# Builds the C++ library (static + shared), the bench and the HTTP service;
# runs the canonical y=8 sequence through (a) the C++ API bench, (b) a pure-C
# link test against the shared library, (c) a Python ctypes FFI client, and
# (d) the Docker-style HTTP service; checks the three fine-grid anchors
# 0.932 / 1.631 / -0.493 V at 5 mV, the skip pattern and 1e-7 charge
# retention; records peak RSS against the 64 MiB working-memory limit.
#
# Usage:
#   scripts/selfcheck.sh [--output-dir DIR]
# Default output dir: $SOLO_CHECK_OUTPUT_DIR if set, else mktemp -d /tmp/solo-check.XXXXXX
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT=""
while [ $# -gt 0 ]; do
    case "$1" in
        --output-dir) OUT="${2:?--output-dir requires a path}"; shift 2 ;;
        --output-dir=*) OUT="${1#*=}"; shift ;;
        -h|--help)
            echo "usage: scripts/selfcheck.sh [--output-dir DIR]"; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done
if [ -z "$OUT" ]; then OUT="${SOLO_CHECK_OUTPUT_DIR:-}"; fi
if [ -z "$OUT" ]; then OUT="$(mktemp -d /tmp/solo-check.XXXXXXXX)"; fi
mkdir -p "$OUT"
LOG="$OUT/selfcheck.log"
: > "$LOG"
exec > >(tee -a "$LOG") 2>&1

PORT="${SELFCHECK_PORT:-18080}"
SRV_PID=""
cleanup() {
    if [ -n "$SRV_PID" ] && kill -0 "$SRV_PID" 2>/dev/null; then
        kill "$SRV_PID" 2>/dev/null || true
        wait "$SRV_PID" 2>/dev/null || true
    fi
}
trap cleanup EXIT INT TERM

echo "=================================================================="
echo " cap_probe self-check"
echo " root      : $ROOT"
echo " output    : $OUT"
echo " date      : $(date -u +%Y-%m-%dT%H:%M:%SZ)"
echo " compiler  : $(g++ --version | head -1)"
echo " python    : $(python3 --version 2>&1)"
echo "=================================================================="

cd "$ROOT"

echo; echo "[1/6] build (make clean && make -j)"
make clean
make -j"$(nproc)"

echo; echo "[2/6] C++ API bench (human + JSON report)"
./build/cap_probe_bench > "$OUT/bench.txt"
./build/cap_probe_bench --json > "$OUT/bench.json"
python3 -I - "$OUT/bench.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["passed"], "bench reported failure"
rss_mib = d["peak_rss_kib"] / 1024.0
assert rss_mib < 64.0, f"RSS {rss_mib:.1f} MiB exceeds 64 MiB"
for c in d["checks"]:
    assert c["pass"], c
print(f"bench JSON: {len(d['steps'])} steps, peak RSS {rss_mib:.1f} MiB, all checks pass")
PY
cp "$OUT/bench.txt" "$OUT/bench_human.txt"

echo; echo "[3/6] pure-C link test against libcap_probe.so"
./build/link_check | tee "$OUT/link_check.txt"

echo; echo "[4/6] Python ctypes FFI client"
python3 -I client/cap_probe_ctypes.py --lib "$ROOT/build/libcap_probe.so" | tee "$OUT/ctypes.txt"

echo; echo "[5/6] HTTP service"
"$ROOT/build/cap_probe_service" --host 127.0.0.1 --port "$PORT" > "$OUT/service.log" 2>&1 &
SRV_PID=$!
HEALTH_OK=0
for _ in $(seq 1 60); do
    if "$ROOT/build/cap_probe_service" --healthcheck --port "$PORT" >/dev/null 2>&1; then
        HEALTH_OK=1; break
    fi
    if ! kill -0 "$SRV_PID" 2>/dev/null; then
        echo "service exited early; log:"; cat "$OUT/service.log"; exit 1
    fi
    sleep 0.25
done
[ "$HEALTH_OK" = "1" ] || { echo "service healthcheck timeout"; cat "$OUT/service.log"; exit 1; }
echo "service healthy on port $PORT"

curl -fsS -X POST "http://127.0.0.1:$PORT/api/v1/solve" \
    -H 'Content-Type: application/json' \
    --data @"$ROOT/examples/canonical_request.json" \
    -o "$OUT/http_canonical.json"
python3 -I scripts/assert_canonical.py "$OUT/http_canonical.json" "$OUT/http_assert.json" >/dev/null
echo "HTTP canonical assertions passed"

curl -fsS -X POST "http://127.0.0.1:$PORT/canonical" \
    -H 'Content-Type: application/json' -d '{}' \
    -o "$OUT/http_canonical_endpoint.json"
python3 -I - "$OUT/http_canonical_endpoint.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d.get("canonical_all_pass") is True, d
print("/canonical anchor check: all pass")
PY

BAD_CODE=$(curl -sS -o "$OUT/http_bad_y.json" -w '%{http_code}' \
    -X POST "http://127.0.0.1:$PORT/solve" -H 'Content-Type: application/json' \
    -d '{"y":[2,8,8],"steps":[{"groups":[{"electrodes":["A","B","C"],"mode":"float"}]}]}')
echo "invalid y HTTP status: $BAD_CODE (expect 400)"
[ "$BAD_CODE" = "400" ]

BADV_CODE=$(curl -sS -o "$OUT/http_bad_v.json" -w '%{http_code}' \
    -X POST "http://127.0.0.1:$PORT/api/v1/solve" -H 'Content-Type: application/json' \
    -d '{"y":[8,8,8],"steps":[{"groups":[{"electrodes":["A","B","C"],"mode":"voltage","voltage":9}]}]}')
echo "out-of-range source HTTP status: $BADV_CODE (expect 400)"
[ "$BADV_CODE" = "400" ]

# Compact DSL + aliases path.
curl -fsS -X POST "http://127.0.0.1:$PORT/api/v1/solve" -H 'Content-Type: application/json' \
    -d '{"y":[3,13,7],"steps":[{"groups":[{"electrodes":"AB","mode":"float"},{"electrodes":["C"],"mode":"voltage","voltage":-3}]}]}' \
    -o "$OUT/http_dsl.json"
python3 -I - "$OUT/http_dsl.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["ok"], d
s = d["steps"][0]
assert abs(s["voltage_coarse"][2] - (-3.0)) < 1e-12
print(f"DSL/alias request OK: y={d['y']} B_fine={s['b_voltage_fine']:+.6f} skipped={s['skipped']}")
PY

cleanup
SRV_PID=""

echo; echo "[6/6] evidence summary"
python3 -I - "$OUT" <<'PY'
import json, os, sys
out = sys.argv[1]
bench = json.load(open(os.path.join(out, "bench.json")))
http = json.load(open(os.path.join(out, "http_canonical.json")))
anchors = [0.932, 1.631, -0.493]
lines = []
lines.append("# cap_probe self-check summary\n")
lines.append(f"- bench passed: **{bench['passed']}**")
lines.append(f"- peak RSS: **{bench['peak_rss_kib']/1024:.1f} MiB** (limit 64 MiB)")
lines.append(f"- grid: coarse N={bench['grid']['coarse_intervals']}, fine N={bench['grid']['fine_intervals']}\n")
lines.append("| step | skipped | B coarse (V) | B fine (V) | anchor (V) | error (mV) |")
lines.append("|---|---|---:|---:|---:|---:|")
for k, s in enumerate(bench["steps"]):
    lines.append(f"| {s['index']} | {s['skipped']} | {s['b_voltage_coarse']:+.6f} | "
                 f"{s['b_voltage_fine']:+.6f} | {anchors[k]:+.3f} | "
                 f"{1000*s['anchor_error_v']:+.3f} |")
lines.append("")
lines.append("HTTP `/api/v1/solve` and `/canonical` agree with the in-process bench; "
             "all assertions in `bench.json`, `http_assert.json`, `link_check.txt`, "
             "`ctypes.txt` passed.")
open(os.path.join(out, "summary.md"), "w", encoding="utf-8").write("\n".join(lines) + "\n")
print("\n".join(lines))
PY

echo; echo "SELF-CHECK PASSED — evidence in $OUT"
