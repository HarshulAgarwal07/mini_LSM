# Repository Guidelines

## Project Structure

MiniLSM is a single-threaded C++17 storage engine. `include/minilsm/mini_lsm.h` contains the
record codec, MemTable, write-ahead log (WAL), SSTable handling, and recovery.
`tests/integrity_test.cpp` runs integrity tests. `benchmarks/engine_bench.cpp` measures writes, successful reads,
and missing-key lookups. Consult `docs/M1.md` for durability plans, `docs/ROADMAP.md` for
milestones, and `docs/BENCHMARKS.md` for recorded results.

## Build and Test

Use Ubuntu under WSL2 for development. From `~/projects/mini_LSM`, run:

```bash
cmake --preset debug
cmake --build --preset debug
ctest --preset debug -V
```

These commands configure Clang with ASan and UBSan, build both executables,
and run the integrity suite with verbose output. The presets live in the WSL
copy. For native Windows builds, follow `docs/M1.md`.

For benchmarks, configure and build Release, then run in a fresh directory:

```bash
cmake --preset release
cmake --build --preset release
bench="$PWD/build/release/bench"
(cd "$(mktemp -d)" && "$bench")
```

Record the compiler, flush threshold, workload size, and sync policy alongside
throughput and p50/p99 latency. Keep generated database files out of commits.

## Coding Style

Use four spaces and C++17. Follow existing names such as `ReadRecord` for
functions, `MiniLSM` for types, `next_seq_` for private members, and
`MAX_KEY_SIZE` for constants. Preserve the 21-byte record header and CRC32C
coverage when changing serialization. Keep the engine single-threaded.

## Testing Guidelines

Use CTest to isolate test data. Running the test binary from the repository
root can delete existing `sst_*.db` files and `test_wal.log`. Add numbered
`assert` cases in `tests/integrity_test.cpp` with descriptive `[PASS]` messages. For recovery
changes, verify values and tombstones after reopening, appending, and reopening
again. Run the full sanitizer suite before submitting.

## Commits and Pull Requests

The history contains only the initial commit. Use short imperative subjects
such as `Reject invalid WAL record lengths`. Describe the failure scenario,
the invariant protected, and test results. Link relevant issues and include
before-and-after measurements for performance changes.

## Agent Instructions

The maintainer writes core engine code. Focus on design review, bug hunting,
build configuration, tests, and benchmarks unless explicitly asked to implement
engine changes.
