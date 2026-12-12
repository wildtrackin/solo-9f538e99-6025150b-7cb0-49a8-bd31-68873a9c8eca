# cap_probe self-check summary

- bench passed: **True**
- peak RSS: **21.4 MiB** (limit 64 MiB)
- grid: coarse N=128, fine N=256

| step | skipped | B coarse (V) | B fine (V) | anchor (V) | error (mV) |
|---|---|---:|---:|---:|---:|
| 1 | False | +0.935393 | +0.933229 | +0.932 | +1.229 |
| 2 | True | +1.629879 | +1.633869 | +1.631 | +2.869 |
| 3 | False | -0.493470 | -0.495304 | -0.493 | -2.304 |

HTTP `/api/v1/solve` and `/canonical` agree with the in-process bench; all assertions in `bench.json`, `http_assert.json`, `link_check.txt`, `ctypes.txt` passed.
