# MiniLSM benchmarks

## Milestone 1 | 2026-12-16

Single-threaded on Intel Core i5-1135G7, Ubuntu 26.04 under WSL2, Linux
6.18.58.1, ext4 in the WSL virtual disk. Clang 21.1.8, C++17, Release
(`-O3 -DNDEBUG`), Google CRC32C 1.1.2. This replaces the Apple Silicon
baseline. Use the same laptop and filesystem for future comparisons.

### Method

- Three rounds, one process per mode in a fresh directory. Rotate the
  starting mode each round. Each table cell is the median of three run-level
  results. Percentiles are per-operation latencies in microseconds.
- Each run uses seed 42, 10,000 generated keys, 100-byte values and a
  1,000-distinct-key MemTable threshold. The timer excludes Open and key setup.
- Run 10,000 puts, then 10,000 sampled hits and 10,000 misses without dropping
  caches. Missing keys sort after all stored keys. Every read was checked.
  Read validation counts toward throughput but follows the latency sample.
- All nine runs produced ten SSTables and a zero-byte WAL. Both CTest suites
  passed in Debug (ASan/UBSan) and Release, covering 16 test groups.
  These results measure performance and functional behavior, not crash survival.

### Results

| Mode | Workload | ops/s | p50 (us) | p99 (us) |
|---|---|---:|---:|---:|
| NONE | fillrandom | 415,392 | 1.0 | 3.6 |
| NONE | readrandom | 2,367 | 315.1 | 1,454.4 |
| NONE | readmissing | 669 | 1,423.9 | 2,399.1 |
| STANDARD | fillrandom | 123,718 | 1.0 | 3.2 |
| STANDARD | readrandom | 2,358 | 320.2 | 1,413.6 |
| STANDARD | readmissing | 672 | 1,445.4 | 2,510.3 |
| FULL | fillrandom | 723 | 1,340.1 | 2,025.3 |
| FULL | readrandom | 2,544 | 296.3 | 1,326.2 |
| FULL | readmissing | 668 | 1,434.5 | 2,478.9 |

### Why the write rates differ

NONE skips explicit syncs. STANDARD syncs the SST, directory and truncated
WAL on each flush. Only 10 of 10,000 puts trigger this work, so p99 can
miss the cost even though throughput includes it. FULL adds a WAL sync
to every mutation. Its initial directory sync occurs outside the timed run.

| Write throughput (ops/s) | Round 1 | Round 2 | Round 3 |
|---|---:|---:|---:|
| NONE | 395,561 | 415,392 | 434,588 |
| STANDARD | 123,718 | 124,972 | 122,381 |
| FULL | 709 | 749 | 723 |

See [README.md](../README.md) for build and run commands.

## Milestone 2A | Standalone Arena | 2026-12-18

The Arena handled **2.90x as many 100-byte allocations per second** as
individual heap allocations. Including cleanup, it handled **4.95x** as
many requests per second. At 8 KiB the two paths were within 1% of
each other. MiniLSM still uses `std::map`. These measurements cover only
allocation and reclamation, with no WAL, sync policy or flush threshold.

### Results

Rates are millions of requests per second. Combined throughput divides
the request count by the sum of allocation and release times. Latencies
are microseconds **per batch of 1,000 requests**. Release measures one
`Reset()` or 1,000 individual `delete[]` calls.

| Request | Allocator | Allocation M/s | Combined M/s | Alloc p50 | Alloc p99 | Release p50 | Release p99 |
|---|---|---:|---:|---:|---:|---:|---:|
| 100 B | Heap | 61.706 | 33.931 | 13.542 | 51.157 | 11.450 | 39.904 |
| 100 B | Arena | 179.152 | 168.036 | 4.435 | 20.118 | 0.321 | 0.852 |
| 16?256 B, aligned to 8 | Heap | 55.670 | 31.733 | 16.176 | 35.695 | 13.798 | 26.913 |
| 16?256 B, aligned to 8 | Arena | 141.537 | 129.131 | 6.069 | 15.838 | 0.665 | 1.822 |
| 8 KiB | Heap | 0.717 | 0.651 | 1298.228 | 2646.307 | 121.291 | 358.074 |
| 8 KiB | Arena | 0.720 | 0.655 | 1263.520 | 2599.830 | 120.903 | 368.871 |

### Where the time and space went

For 100-byte requests, each 4 KiB block holds 40 allocations. The Arena
releases just 25 blocks per batch, bringing median cleanup time down from
11.450 to 0.321 microseconds. The mixed workload needed 36 blocks and
achieved 2.54x allocation throughput and 4.07x combined throughput.
Each 8 KiB request needed its own dedicated heap allocation, so both
paths released 1,000 blocks.

| Request | Payload B | Alignment padding B | Unused capacity B | Arena capacity B | Payload / capacity |
|---|---:|---:|---:|---:|---:|
| 100 B | 100,000 | 0 | 2,400 | 102,400 | 97.66% |
| 16?256 B, aligned to 8 | 137,457 | 3,570 | 6,429 | 147,456 | 93.22% |
| 8 KiB | 8,192,000 | 0 | 0 | 8,192,000 | 100.00% |

These figures come from the requested sizes, `UsedBytes()` (payload plus
padding) and `AllocatedBytes()` (block capacity) immediately before reset.
They exclude allocator metadata and the Arena's vector of block pointers.
Total process memory and heap overhead were not measured.

### Method and reproduction

- Single thread, Intel Core i5-1135G7, Ubuntu under WSL2, Linux 6.18.58.1,
  glibc 2.43, Clang 21.1.8, C++17 Release (`-O3 -DNDEBUG`).
- Three fresh processes. Each cell is the median of three run-level
  measurements. Speedups are ratios of median rates. In each process,
  each workload warms up for 20 paired batches, then measures 500 paired
  batches, alternating which allocator goes first. The mixed sizes use
  `16 + rng() % 241` with `std::mt19937` seeded at 42, replayed each batch.
- Both paths use zero-initialized backing arrays, store pointers and write
  the first and last byte of each request. The heap uses `new char[size]()`.
  The Arena uses `AllocateAligned(size, 8)` for mixed sizes and `Allocate`
  otherwise. Each workload reuses one Arena. Reset frees the blocks and
  retains the vector's capacity.
- `steady_clock` times each batch phase separately. Payload endpoint and
  alignment checks run between phases, outside both timers. All checks
  passed. All 22 test groups also passed under Debug (ASan/UBSan) and
  Release with test assertions enabled.

```bash
cmake --preset release
cmake --build --preset release
bench="$PWD/build/release/arena_bench"
for round in 1 2 3; do
    run=$(mktemp -d) || break
    (cd "$run" && "$bench") || break
done
```
