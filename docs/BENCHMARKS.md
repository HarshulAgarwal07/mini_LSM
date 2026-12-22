# MiniLSM benchmarks

For the current leveled engine, start with the [compaction report](M5_BENCHMARKS.md). Earlier sections record measurements made at each milestone. Their file layouts and scheduling behavior differ from the current defaults.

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
| 16-256 B, aligned to 8 | Heap | 55.670 | 31.733 | 16.176 | 35.695 | 13.798 | 26.913 |
| 16-256 B, aligned to 8 | Arena | 141.537 | 129.131 | 6.069 | 15.838 | 0.665 | 1.822 |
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
| 16-256 B, aligned to 8 | 137,457 | 3,570 | 6,429 | 147,456 | 93.22% |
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

## M3.5C | Indexed SSTables | 2026-12-19

Single-threaded Release build on Intel i5-1135G7, Ubuntu 26.04.1 under
WSL2, ext4, Clang 21.1.8, C++17 (`-O3 -DNDEBUG`). Each table has a
4 KiB target data payload per block, CRC32C checksums, a resident sparse
index and an open file stream. Bloom filters and the block cache are still
absent. The comparison includes all these changes together.

Same engine workload as M1 (seed 42, 10,000 operations per phase, 100-byte
values, flush at 1,000 distinct keys). Three fresh processes per mode in
empty directories. Rotate NONE, STANDARD, FULL by one position each round.
Each cell is the median of the three run-level measurements. The final
column divides throughput by the historical M1 median. All nine runs
verified reads, created ten SSTables and left an empty WAL. Open is
untimed and the OS page cache remains warm after writes.

| Mode | Workload | ops/s | p50 (us) | p99 (us) | vs M1 |
|---|---|---:|---:|---:|---:|
| NONE | fillrandom | 618,560 | 1.0 | 3.1 | 1.49x |
| NONE | readrandom | 108,226 | 8.5 | 26.0 | 45.72x |
| NONE | readmissing | 4,690,957 | 0.2 | 0.3 | 7,011.89x |
| NONE | readinrange | 64,608 | 14.3 | 32.2 | N/A |
| STANDARD | fillrandom | 137,690 | 1.1 | 4.9 | 1.11x |
| STANDARD | readrandom | 116,993 | 8.1 | 25.7 | 49.62x |
| STANDARD | readmissing | 4,685,289 | 0.2 | 0.3 | 6,972.16x |
| STANDARD | readinrange | 63,596 | 14.4 | 36.2 | N/A |
| FULL | fillrandom | 731 | 1,319.3 | 2,163.3 | 1.01x |
| FULL | readrandom | 114,718 | 8.2 | 26.6 | 45.09x |
| FULL | readmissing | 3,899,856 | 0.2 | 0.4 | 5,838.11x |
| FULL | readinrange | 66,001 | 14.3 | 33.3 | N/A |

The original `readmissing` probes sort above every stored key. Every index
can reject them without a data-block read. At this scale the timer and
string construction contribute to the measured cost.

The new final phase, `readinrange`, probes absent keys inside the global
key range. Append `/` to each generated key, using the smallest key in
place of the largest. The suffix sorts before any decimal digit. Probes
are built outside the timer and may require a candidate block in multiple
tables. Use this phase as the baseline for Bloom filters. M1 had no such
phase. Follow the [README](../README.md) benchmark commands for each round.

## M3.6 | Per-table Bloom filters | 2026-12-19

Same M3.5C workload and machine (i5-1135G7, WSL2 Ubuntu, ext4, Clang
21.1.8, C++17 Release). Three rounds rotating NONE, STANDARD and FULL,
each process in a fresh directory. Median of three run-level results per
cell, with throughput relative to the recorded M3.5C median. Seed 42,
10,000 operations per phase, 100-byte values, 1,000 distinct keys per
flush. All nine runs passed read verification and ended with ten tables
and an empty WAL. No application block cache.

Each table stores one checksummed filter with 10 bits/key and seven
probes. All 90 table footers pointed to 1,255-byte filters immediately
before their indexes (1,250 bytes of bits, version byte and CRC32C).
The reader loads each filter once and probes it before index lookup.
All 40 test groups passed in Debug (ASan/UBSan) and Release.

| Mode | Workload | ops/s | p50 (us) | p99 (us) | vs M3.5C |
|---|---|---:|---:|---:|---:|
| NONE | fillrandom | 546,570 | 1.0 | 3.4 | 0.88x |
| NONE | readrandom | 500,751 | 1.8 | 4.9 | 4.63x |
| NONE | readmissing | 2,840,694 | 0.3 | 0.5 | 0.61x |
| NONE | readinrange | 1,860,161 | 0.4 | 2.5 | 28.79x |
| STANDARD | fillrandom | 142,683 | 1.0 | 3.6 | 1.04x |
| STANDARD | readrandom | 464,432 | 1.9 | 4.9 | 3.97x |
| STANDARD | readmissing | 2,750,856 | 0.3 | 0.5 | 0.59x |
| STANDARD | readinrange | 1,746,474 | 0.4 | 3.1 | 27.46x |
| FULL | fillrandom | 703 | 1,339.3 | 2,442.0 | 0.96x |
| FULL | readrandom | 468,822 | 1.9 | 4.6 | 4.09x |
| FULL | readmissing | 2,848,191 | 0.3 | 0.5 | 0.73x |
| FULL | readinrange | 1,929,028 | 0.4 | 2.3 | 29.23x |

In-range misses gained 27.46x to 29.23x. Filters can skip candidate
blocks across multiple tables. Successful reads also benefit when newer
tables lack the key. Out-of-range misses lost throughput in every mode.
These probes exceed every table's last key, which the index already
rejected cheaply. Checking that boundary before hashing is worth testing.

NONE write throughput fell 11.6%. Filter construction and serialization
add work at flush, but three runs against a historical baseline cannot
isolate the cost from machine variability.

## M3.6 follow-up | Check the largest key before hashing | 2026-12-19

Same M3.6 laptop and WSL2 setup, Clang 21.1.8 Release, seed 42, 10,000
operations per phase, 100-byte values, flush at 1,000 distinct keys.
Three rotating rounds in fresh directories, with verified reads, ten
SSTables and an empty WAL in all nine runs. Ratios compare median rates
with the earlier Bloom-first runs. All 40 test groups passed in both
Debug (ASan/UBSan) and Release.

| Mode | Workload | ops/s | p50 (us) | p99 (us) | vs Bloom first |
|---|---|---:|---:|---:|---:|
| NONE | fillrandom | 490,395 | 1.0 | 3.7 | 0.90x |
| NONE | readrandom | 420,344 | 2.0 | 6.4 | 0.84x |
| NONE | readmissing | 10,213,566 | 0.1 | 0.1 | 3.60x |
| NONE | readinrange | 1,418,382 | 0.4 | 3.7 | 0.76x |
| STANDARD | fillrandom | 123,708 | 1.0 | 5.5 | 0.87x |
| STANDARD | readrandom | 477,297 | 1.9 | 4.4 | 1.03x |
| STANDARD | readmissing | 11,618,909 | 0.1 | 0.1 | 4.22x |
| STANDARD | readinrange | 1,819,403 | 0.4 | 2.4 | 1.04x |
| FULL | fillrandom | 720 | 1,311.2 | 2,409.4 | 1.02x |
| FULL | readrandom | 364,013 | 2.3 | 7.8 | 0.78x |
| FULL | readmissing | 8,904,878 | 0.1 | 0.2 | 3.13x |
| FULL | readinrange | 1,239,681 | 0.4 | 5.6 | 0.64x |

### Paired comparison

The three-round results varied considerably, even on writes. To isolate
the read-path change, run 20 pairs in NONE mode, alternating which binary
runs first. The control omits only the early return for keys above the
table maximum. Each process uses a fresh directory and the same workload.
Rates below are medians rounded to the nearest operation per second.
The ratio is the median of the 20 individual throughput ratios.

| Workload | Bloom first ops/s | Upper bound first ops/s | Paired ratio | Faster pairs |
|---|---:|---:|---:|---:|
| fillrandom | 567,873 | 580,534 | 1.029x | 14/20 |
| readrandom | 502,138 | 507,475 | 1.022x | 14/20 |
| readmissing | 2,785,852 | 11,430,128 | 4.121x | 20/20 |
| readinrange | 1,806,846 | 1,785,298 | 0.967x | 8/20 |

The consistent gain was for keys above the maximum of every table.
The in-range miss ratio suggests a small cost from the extra comparison.
Successful reads showed no consistent large regression in the paired run.
The check does not apply to keys below the minimum. At these short
durations the timer and key construction contribute materially to latency.

## M3.7 | LRU block cache | 2026-12-20

Single-threaded Clang 21 Release, Intel i5-1135G7, Ubuntu WSL2, ext4.
Use the engine benchmark with sync NONE, 1,000 distinct keys per flush,
seed 42, 10,000 operations per phase and 100-byte values. Run 15 rounds
rotating the order of 0, 65536 and 4194304 cache bytes. Each process uses
a fresh directory. All 45 runs verified reads, ten SSTables and empty WAL.
Rates and batch-level counters are medians per configuration. Latencies
are medians of per-run operation percentiles. Ratios compare median rates
to the disabled cache in this same experiment.

| Phase | Budget | ops/s | p50 (us) | p99 (us) | Block hit rate | Evictions | vs off |
|---|---|---:|---:|---:|---:|---:|---:|
| readhot | Off | 532,455 | 1.6 | 3.1 | N/A | 0 | 1.00x |
| readhot | 64 KiB | 1,771,898 | 0.5 | 1.1 | 99.95% | 5 | 3.33x |
| readhot | 4 MiB | 1,866,323 | 0.5 | 0.7 | 100.00% | 0 | 3.51x |
| readinrange | Off | 1,504,987 | 0.4 | 3.8 | N/A | 0 | 1.00x |
| readinrange | 64 KiB | 1,334,364 | 0.4 | 4.4 | 5.33% | 835 | 0.89x |
| readinrange | 4 MiB | 2,029,615 | 0.4 | 1.4 | 100.00% | 0 | 1.35x |
| readmissing | Off | 10,360,407 | 0.1 | 0.1 | N/A | 0 | 1.00x |
| readmissing | 64 KiB | 10,023,796 | 0.1 | 0.1 | N/A | 0 | 0.97x |
| readmissing | 4 MiB | 9,872,487 | 0.1 | 0.1 | N/A | 0 | 0.95x |
| readrandom | Off | 432,107 | 2.0 | 5.7 | N/A | 0 | 1.00x |
| readrandom | 64 KiB | 369,563 | 2.4 | 6.7 | 5.06% | 9,901 | 0.86x |
| readrandom | 4 MiB | 1,031,778 | 0.7 | 5.2 | 96.74% | 0 | 2.39x |

Execution order is fillrandom, readrandom, readmissing, readinrange and
readhot. The application cache starts empty, persists between phases and
counts only cacheable block probes after index and Bloom checks. One Get
can make several probes. The OS page cache stays warm. The hot phase cycles
through eight keys from the newest table. Out-of-range misses bypass the
cache entirely, so timing differences on that phase are inconclusive.

The 4 MiB cache held all 340 data blocks (1,348,735 serialized bytes).
The 64 KiB cache evicted 9,901 blocks during random reads and reduced
throughput by 14%, but retained the small hot set. Gains therefore depend
on locality and how much of the working set fits. The budget counts
encoded bytes, excluding list nodes, hash buckets and allocator overhead.

## M4.6 | Range scans | 2026-12-20

Clang 21.1.8 Release (`-O3 -DNDEBUG`), Intel i5-1135G7, Ubuntu WSL2,
ext4, single thread, sync NONE, 1,000 distinct keys per flush, 100-byte
live values, default 4 MiB point cache. All inputs were flushed and the
WAL was empty. Scans bypassed the application cache. The Linux page cache
was warm. These timings measure in-memory and buffered file work together.

- **distinct** shuffles 10,000 unique keys across ten SSTables.
- **single** stores one generation of 1,000 keys with 20% tombstones.
- **overlap** writes ten generations of those 1,000 keys, rotating the
  deleted fifth each generation. The latest state matches single exactly.

Width counts consecutive key positions in the half-open interval, including
deleted keys. Each width uses seed 42 for random starts and ten untimed
warmups. Full-width scans always start at the first key. All results were
checked for order, values and count outside the timer. Timing covers the
Scan call through return of the owning vector, excluding result destruction.
Rates use summed call time. The table reports medians of nine process rates
and per-process latency percentiles. Scans and mean rows are per run.

| Layout | Width | Scans | Mean rows | Scans/s | Live rows/s | p50 us | p99 us |
|---|---:|---:|---:|---:|---:|---:|---:|
| distinct | 1 | 2,000 | 1.00 | 61,052 | 61,052 | 15.42 | 33.92 |
| distinct | 10 | 2,000 | 10.00 | 56,296 | 562,962 | 16.67 | 34.94 |
| distinct | 100 | 2,000 | 100.00 | 29,505 | 2,950,492 | 32.00 | 72.87 |
| distinct | 1,000 | 300 | 1000.00 | 4,634 | 4,634,209 | 203.87 | 390.57 |
| distinct | 10,000 | 300 | 10000.00 | 411 | 4,113,472 | 2,280.84 | 3,812.79 |
| single | 1 | 2,000 | 0.81 | 575,442 | 465,820 | 1.63 | 3.28 |
| single | 10 | 2,000 | 8.00 | 390,349 | 3,122,791 | 2.17 | 4.48 |
| single | 100 | 2,000 | 80.00 | 81,120 | 6,489,627 | 11.51 | 26.40 |
| single | 1,000 | 300 | 800.00 | 8,881 | 7,104,998 | 103.85 | 238.64 |
| overlap | 1 | 2,000 | 0.81 | 52,353 | 42,380 | 17.86 | 49.36 |
| overlap | 10 | 2,000 | 8.00 | 33,194 | 265,549 | 25.13 | 66.96 |
| overlap | 100 | 2,000 | 80.00 | 7,064 | 565,081 | 136.85 | 240.71 |
| overlap | 1,000 | 300 | 800.00 | 762 | 609,864 | 1,263.24 | 2,088.89 |

The 1,000-key range in single and overlap returns the same 800 rows.
Median p50 increased from 103.85 to 1,263.24 us (12.2x). Overlap traverses
10,000 physical records and merges ten sources. This measures their combined
cost. Use this pair as a baseline for M5. For distinct keys, widening the
range from one to ten keys added only 1.25 us to p50 as the scan shared
the initial seeks across more records.

Reproduce all 27 runs from the project root after the Release build.
Each invocation prints CSV and leaves the database in its temporary directory.

```bash
bench="$PWD/build/release/scan_bench"
modes=(distinct single overlap)
for r in {0..8}; do
    for j in {0..2}; do
        mode=${modes[(r+j)%3]}
        run=$(mktemp -d) || break 2
        echo "round=$r mode=$mode"
        (cd "$run" && "$bench" "$mode") || break 2
    done
done
```

## M5.10 | Synchronous leveled compaction | 2026-12-22

The [M5 benchmark report](M5_BENCHMARKS.md) covers 97 Release processes,
including a million-key database, paired runs with scheduling disabled and
enabled, write stalls, amplification, tombstones, sync policies and the
4/16/64 MiB output-size sweep. The report links to individual runs and
includes reproduction commands.

On the M4-style overlap workload, automatic scheduling reduced median scan
time from 1,228 to 287 us. Explicitly merging the two remaining L0 files
reduced it to 96 us. At 256,000 shuffled keys, median hit throughput rose
4.05x while write throughput fell 7.25x.
