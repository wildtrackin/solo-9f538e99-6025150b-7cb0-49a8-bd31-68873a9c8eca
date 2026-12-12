# AddressSanitizer / UBSan run (optional hardening)

Command (outside the agent command sandbox, which otherwise makes the ASan
runtime emit a harmless-but-flooding DEADLYSIGNAL loop in this container):

    g++ -std=c++17 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
        -Iinclude -Isrc src/cap_core.cpp src/c_api.cpp bench/bench.cpp -pthread \
        -o /tmp/asan/bench
    ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    ./bench --json > asan_bench.json 2> asan_bench.err

Results on the default N=128/256 grid:

- `asan_bench.err` is **empty**: no AddressSanitizer, leak or UB diagnostic.
- Anchor errors are identical to the optimized build
  (+1.23 / +2.87 / -2.30 mV); skip and bookkeeping checks pass.
- The only failing bench check is `memory_under_64MiB` because the ASan/UBSan
  instrumented process reports ~490 MiB RSS (sanitizer overhead). The real
  optimized library peak RSS is **21.3 MiB** (see ../selfcheck/bench.json).
