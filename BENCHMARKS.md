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

See [README.md](README.md) for build and run commands.
