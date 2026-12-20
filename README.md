# MiniLSM

A single-threaded C++17 LSM-tree storage engine for Linux. The executables
run integrity tests and benchmarks. There is no interactive database shell.

## Project layout

| Directory | Contents |
|---|---|
| [include/minilsm/](include/minilsm/) | Header-only engine, file wrapper and standalone Arena |
| [tests/](tests/) | Engine integrity, file fault injection and Arena tests |
| [benchmarks/](benchmarks/) | Engine and standalone Arena benchmarks |
| [docs/](docs/) | [Roadmap](docs/ROADMAP.md), recovery notes and benchmark results |
| `build/` | Local CMake output and isolated test data |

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

## Block cache

Each database shares a 4 MiB LRU cache across its immutable SSTables.
Pass the byte budget as the second constructor argument, e.g.
`MiniLSM db(SyncMode::STANDARD, 65536);`. Zero disables caching.
`db.CacheStats()` returns cumulative hits, misses, evictions and current
serialized block bytes. The budget excludes container and allocator overhead.
Oversized blocks bypass the cache. Each numeric SSTable ID must be unique.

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
[BENCHMARKS.md](docs/BENCHMARKS.md) for workload settings and results.
See [M1.md](docs/M1.md) for a step-by-step recovery example.

The engine benchmark accepts an optional cache size in bytes after the mode,
e.g. `"$bench" NONE 0` in an empty directory.

## Range scans

`db.Scan(start, end)` returns an owning vector of live key-value pairs in
ascending key order over `[start, end)`. Equal or reversed bounds return an
empty vector. Scans bypass the point cache. Results occupy memory proportional
to the returned data.

After the Release build, run the verified range workloads in fresh directories.

```bash
scan="$PWD/build/release/scan_bench"
for layout in distinct single overlap; do
    run=$(mktemp -d) || break
    (cd "$run" && "$scan" "$layout") || break
done
```
