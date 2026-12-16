# MiniLSM

A single-threaded C++17 LSM-tree storage engine for Linux. The executables
run integrity tests and benchmarks. There is no interactive database shell.

## Build and test

In Ubuntu (WSL2), install Git, CMake, Ninja, Clang, and the Clang sanitizer
runtime. CMake fetches Google CRC32C on the first configure.

```bash
cd ~/projects/mini_LSM
cmake --preset debug
cmake --build --preset debug
ctest --preset debug -V
```

Debug enables ASan and UBSan. Use CTest because the integrity tests delete
matching database files in their working directory.

## Benchmark

```bash
cmake --preset release
cmake --build --preset release
bench="$PWD/build/release/bench"
for mode in NONE STANDARD FULL; do
    run=$(mktemp -d) || break
    (cd "$run" && "$bench" "$mode") || break
done
```

Each run needs an empty directory and leaves its database there. See
[BENCHMARKS.md](BENCHMARKS.md) for workload settings and results.
See [M1.md](M1.md) for a step-by-step recovery example.
