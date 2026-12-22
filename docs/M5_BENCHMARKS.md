# M5.10 | Synchronous compaction benchmarks | 2026-12-22

**Compaction helped most when the same keys were rewritten. Its main cost was the delay seen by the individual write that triggered a large merge.** On the 96k-key update workload, automatic compaction cut median 1,000-position scan time from 5.22 ms to 0.65 ms and final storage from 236 MiB to 95 MiB. Write throughput fell from 211k to 37k mutations/s.

The suite ran 13,897,000 mutations in 97 Release processes. All checks passed. Both CTest presets passed 12/12, including ASan and UBSan in Debug. A separate sanitizer smoke run exercised the new harness with 12,000 STANDARD mutations. Timings below come from Release. See [measurement details and raw CSVs](#reproduction-and-measurement).

## Revisiting the M4 scan gap

Each layout returns the same 800 live rows across 1,000 positions. The ten-generation workload shuffles writes and rotates deletions. All four rows use the current engine. The historical [M4 measurement](BENCHMARKS.md) was 1,263.24 us for ten tables and 103.85 us for one.

| Configuration | Final files | Full scan p50 us | p99 us | Live rows/s |
|---|---:|---:|---:|---:|
| Ten generations, scheduling off | 10 | 1,228.08 | 1,859.96 | 629,900 |
| Ten generations, automatic | 3 | 287.31 | 459.47 | 2,712,569 |
| Automatic plus one explicit L0 merge | 1 | 96.26 | 176.82 | 7,791,649 |
| Single generation control | 1 | 110.67 | 212.19 | 6,788,002 |

The automatic policy merged after flushes four and eight. Two L0 files and one L1 file remained after flush ten. That yielded a **4.27x** improvement in median latency. One explicit CompactLevel(0) after loading yielded **12.76x** over the same unmerged baseline. The final merge cost is outside the scan timer. The single-generation control still contains 200 tombstones, while the final merge can discard those tombstones.

## Larger databases and repeated updates

Sequential and random loads insert each key once. Churn 8k runs 20 generations of 100-byte values. Churn 16k runs eight generations and churn 96k runs three generations. All other values in this section are 1,024 bytes. The cache is 4 MiB. Manual leaves files unmerged. Auto runs the default scheduler with no explicit final merge.

| Workload | Policy | Writes/s | Hits/s | Misses/s | Hit p50 / p99 us | Scan p50 / p99 us |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| random 128k | manual | 222,446 | 96,629 | 82,262 | 8.80 / 36.15 | 1,865 / 2,801 |
| random 128k | auto | 37,384 | 271,533 | 4,855,842 | 3.39 / 10.16 | 654 / 1,066 |
| churn 16k | manual | 279,809 | 317,374 | 84,245 | 3.16 / 10.59 | 7,371 / 10,041 |
| churn 16k | auto | 76,070 | 421,477 | 13,778,963 | 2.62 / 7.14 | 467 / 728 |
| seq 128k | manual | 253,375 | 207,837 | 1,752,202 | 4.11 / 13.97 | 697 / 1,044 |
| seq 128k | auto | 219,252 | 240,976 | 5,484,044 | 3.63 / 13.85 | 630 / 920 |
| churn 8k | manual | 512,406 | 1,210,564 | 89,238 | 0.72 / 4.22 | 5,616 / 8,370 |
| churn 8k | auto | 305,730 | 1,615,060 | 14,210,783 | 0.52 / 2.66 | 99 / 169 |
| seq 1M | manual | 177,496 | 124,780 | 239,416 | 6.91 / 36.59 | 702 / 1,391 |
| seq 1M | auto | 182,512 | 188,278 | 2,780,166 | 4.90 / 15.43 | 632 / 1,080 |
| random 256k | manual | 199,855 | 47,549 | 31,022 | 17.81 / 71.87 | 2,873 / 4,430 |
| random 256k | auto | 27,567 | 192,382 | 3,769,805 | 4.00 / 18.59 | 715 / 1,335 |
| churn 96k | manual | 210,644 | 117,591 | 35,134 | 6.79 / 29.58 | 5,215 / 7,847 |
| churn 96k | auto | 37,123 | 294,936 | 4,935,936 | 3.16 / 8.88 | 649 / 1,061 |

At 256k shuffled keys, successful reads rose 4.05x and median scan latency improved 4.02x. Writes ran 7.25x slower. Throughput varied substantially between runs on this laptop. In the three matched rounds, auto write rates were 36.1k, 27.6k and 14.5k/s against 260.6k, 199.9k and 70.3k/s. The direction was consistent. The small difference in sequential million-key write throughput fell inside the observed variation.

## When a write stalls

Only 67 of 256,000 shuffled writes triggered compaction, about 0.026%. The overall p99 of 9.34 us hides almost all the time spent waiting. The slowest compacting calls in the three runs took 453 ms, 639 ms and 1,538 ms. The last column below measures the share of total mutation time spent inside calls that also performed compaction. The maximum column is the median of each run's slowest compacting call.

| Auto workload | Write p50 / p99 us | Plain flush p50 ms | Compacting calls | Compacting p50 ms | Median run max ms | Time in compacting calls |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| random 128k | 1.78 / 8.49 | 1.94 | 33 | 92.74 | 171.48 | 85.7% |
| churn 16k | 1.71 / 6.80 | 1.63 | 32 | 39.15 | 53.49 | 74.4% |
| seq 128k | 1.85 / 7.43 | 2.21 | 33 | 2.37 | 4.30 | 13.0% |
| churn 8k | 1.22 / 6.09 | 0.49 | 40 | 4.70 | 7.40 | 38.2% |
| seq 1M | 2.01 / 7.51 | 2.25 | 266 | 2.45 | 89.11 | 15.3% |
| random 256k | 2.27 / 9.34 | 2.32 | 67 | 121.81 | 638.98 | 87.3% |
| churn 96k | 1.71 / 6.41 | 1.63 | 75 | 88.44 | 257.24 | 87.8% |

This is the first place to investigate a performance improvement. Track a budget for bytes rewritten per maintenance event and compare it with the whole-level policy. Retain the existing overlap and tombstone invariants. Changing output size alone does little for widely scattered writes.

## Amplification

Write and space ratios use logical user bytes as their denominators. Blocks per hit and per miss measure data block loads after the engine cache. The miss workload targets absent keys inside the database range.

| Workload | Policy | Write amp | Space amp | Blocks/hit | Blocks/miss |
| --- | ---: | ---: | ---: | ---: | ---: |
| random 128k | manual | 2.056 | 1.033 | 1.635 | 1.118 |
| random 128k | auto | 10.829 | 1.032 | 0.977 | 0.017 |
| churn 16k | manual | 2.067 | 8.323 | 0.770 | 1.089 |
| churn 16k | auto | 5.990 | 1.032 | 0.716 | 0.005 |
| seq 128k | manual | 2.056 | 1.033 | 0.973 | 0.008 |
| seq 128k | auto | 2.056 | 1.033 | 0.973 | 0.008 |
| churn 8k | manual | 2.532 | 25.753 | 0.022 | 1.056 |
| churn 8k | auto | 4.835 | 1.212 | 0.021 | 0.000 |
| seq 1M | manual | 2.074 | 1.033 | 0.997 | 0.008 |
| seq 1M | auto | 2.080 | 1.033 | 0.997 | 0.008 |
| random 256k | manual | 2.058 | 1.033 | 2.338 | 2.298 |
| random 256k | auto | 12.120 | 1.032 | 0.992 | 0.019 |
| churn 96k | manual | 2.071 | 3.121 | 1.467 | 2.533 |
| churn 96k | auto | 13.247 | 1.249 | 0.966 | 0.016 |

The shuffled 256k load traded more rewrites for fewer probes. Mean block loads on absent keys fell from 2.298 to 0.019. Sequential data showed almost identical block counts under both policies. In that case, binary search over sorted level metadata reduced the CPU work of finding a candidate.

## File lifecycle and tombstone reclamation

| Workload | Policy | L0/L1/L2/L3 files | MiB stored | Records | Tombstones | Open ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| random 128k | manual | 128 | 130.34 | 128,000 | 0 | 3.09 |
| random 128k | auto | 0/5/5 | 130.32 | 128,000 | 0 | 1.90 |
| churn 16k | manual | 128 | 105.06 | 128,000 | 25,600 | 2.89 |
| churn 16k | auto | 0/1 | 13.03 | 12,800 | 0 | 0.25 |
| seq 128k | manual | 128 | 130.34 | 128,000 | 0 | 2.93 |
| seq 128k | auto | 0/64/64 | 130.34 | 128,000 | 0 | 3.07 |
| churn 8k | manual | 160 | 17.29 | 160,000 | 32,000 | 1.72 |
| churn 8k | auto | 0/1 | 0.81 | 6,400 | 0 | 0.10 |
| seq 1M | manual | 1000 | 1,018.26 | 1,000,000 | 0 | 29.00 |
| seq 1M | auto | 0/40/320/640 | 1,018.26 | 1,000,000 | 0 | 23.87 |
| random 256k | manual | 256 | 260.67 | 256,000 | 0 | 8.43 |
| random 256k | auto | 0/5/13 | 260.64 | 256,000 | 0 | 3.74 |
| churn 96k | manual | 288 | 236.38 | 288,000 | 57,600 | 6.85 |
| churn 96k | auto | 0/2/5 | 94.60 | 96,844 | 4,035 | 1.18 |

The million-key database reached L3 and occupied about 1.07 GB. Its initial ranges were disjoint. Trivial moves kept every one of the 1,000 files and their open readers. The target output size does not coalesce files moved this way. File descriptor growth deserves monitoring on larger sequential workloads.

Churn 16k finished with 12,800 live rows and no tombstones. Churn 96k retained roughly 4,000 tombstones across multiple levels. Deeper ranges can require those markers to prevent older values from resurfacing. All deleted-key checks passed after reopening.

## Output file size

Each run starts with 48,000 shuffled keys and 1,024-byte values. Hot then rewrites the same 1,000 neighboring keys 24 times. The figures include the initial load. File counts are final. Peak RSS includes the benchmark and its expected-state data.

| Workload | Target MiB | Files | Writes/s | Write amp | Compacting p50 ms | Peak RSS MiB | Scan p50 us |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| random | 4 | 13 | 46,693 | 8.765 | 63.12 | 15.0 | 858 |
| random | 16 | 4 | 36,611 | 8.764 | 71.84 | 24.0 | 680 |
| random | 64 | 1 | 40,571 | 8.764 | 81.96 | 59.3 | 592 |
| hot | 4 | 13 | 56,930 | 6.870 | 42.19 | 15.3 | 635 |
| hot | 16 | 4 | 48,226 | 7.895 | 49.95 | 24.7 | 670 |
| hot | 64 | 1 | 34,510 | 10.657 | 111.71 | 59.9 | 588 |

For localized updates, 4 MiB improved write throughput by 18% over 16 MiB and reduced write amplification by 13%. It also left 13 readers open instead of four. For random loads the input ranges typically span nearly the entire level, making write amplification almost identical. The 64 MiB target exceeded the entire dataset here. Keep 16 MiB as the general default pending tests on a larger hot set. The sweep supports testing 4 MiB for workloads dominated by local updates.

## Sync cost

The sync comparison uses 8,000 mutations across eight generations of 1,000 keys and 100-byte values. Each run has six plain flushes and two compactions. This smaller test isolates the chosen sync policy on an identical input stream. It does not measure sustained durable throughput on the million-key workload.

| Sync | Writes/s | Write p50 us | Write p99 us | Plain flush p50 ms | Compacting p50 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| NONE | 331,043 | 1.63 | 8.60 | 0.82 | 2.01 |
| STANDARD | 87,514 | 1.02 | 3.23 | 7.65 | 14.71 |
| FULL | 694 | 1,359.00 | 2,380.95 | 8.84 | 17.43 |

## Reproduction and measurement

All 97 measured processes ran sequentially in fresh ext4 directories in WSL2 Ubuntu 26.04.1 on an i5-1135G7 with 7.6 GiB guest RAM. The runner creates and removes one directory per process under the checkout's ignored build tree. The system's /tmp is tmpfs. These results include buffered I/O on a warm Linux page cache. The million-key database exceeds the 4 MiB engine cache by roughly 250x but fits in RAM.

Use the WSL checkout, Clang 21.1.8, Ninja, Google CRC32C 1.1.2 and the C++17 Release preset with -O3 -DNDEBUG.

    cmake --preset release
    cmake --build --preset release
    python3 benchmarks/run_compaction.py scans scale large deep sync size

The runner accepts any subset of those suite names. It writes one CSV per suite under build/m5. For the target-size sweep it builds two additional executables with a temporary include directory overriding only the writer's default target. The normal binary remains at 16 MiB. Budget several GiB of available disk space and more than 1,000 open file descriptors. Re-running replaces the reports under build/m5.

### Controls

- Manual and automatic use the same M5 engine. Manual disables scheduling and leaves flushed files in L0. Historical M4 numbers are context only. The paired control includes M5 MANIFEST overhead.
- Both policies use a single thread, a 4 MiB point cache and 1,000 distinct keys per flush. Automatic schedules at most one level per successful flush. L0 triggers at four files. L1 starts at 64 MiB with 10x capacity growth. The default output target is 16 MiB of encoded records. Unless explicitly stated, sync is NONE.
- Each scale, large, deep, sync and size result is the median of three per-process results with seeds 42, 43 and 44. The manual and auto order reverses in the middle round. The sync and size suites rotate the first configuration. The M4-style scan suite rotates four layouts across seven rounds with seed 42. The sample sizes characterize this machine and do not establish statistical significance.
- Decimal k means 1,000 keys. Keys are fixed-width 10-byte strings. Random means a shuffled permutation of unique keys. Churn reshuffles each generation and deletes a rotating fifth of the keys, overwriting the other four fifths. Hot starts with a shuffled load and repeatedly updates the same contiguous middle 1,000 keys. Each generation ends on a flush boundary. Reopen, hits, misses and scans follow the load in that order.
- Each compaction benchmark process reopens the database and checks 10,000 random live-key hits, 10,000 absent keys formed by appending an exclamation mark between adjacent key positions, and 100 random scans of 1,000 positions. It then verifies the entire visible keyspace in chunks against the expected order, values and deletion state, queries each final deletion, and walks all physical records. WAL length, file count and maintenance success are checked. The small scan comparison checks each returned row and point-cache bypass.
- The 1,000-position scans return 800 rows under churn and 1,000 on unique loads. The small scan suite uses ten warmups per width and 300 measured full-width scans. The other suites measure from the first call with a fresh application cache at reopen. Throughput uses summed call durations. Timers exclude workload generation, validation and destruction of returned scan vectors. The general benchmark uses nearest-rank percentiles. The small scan suite keeps the earlier scan benchmark's indexing convention.

### Reading the raw CSVs

- [Scale](m5/scale.csv), [large](m5/large.csv), [deep churn](m5/deep.csv), [sync](m5/sync.csv), [target size](m5/size.csv) and [M4-style scans](m5/scans.csv). The CSVs retain individual runs. Derived ratios in the report divide the corresponding medians unless otherwise noted.
- General benchmark suffixes n, ops, p50, p99, max and us denote call count, calls/s, percentile latency, maximum and total call time. All latency fields are in microseconds. The open sample is a single call per run. Layout gives file counts from L0 down. Peak KiB is the entire benchmark process, including reference state and latency samples.
- Write amplification is successful bytes passed to write(2) for WAL, SSTables and MANIFESTs during mutation calls divided by input key and value bytes. Deletes contribute key bytes. Initial Open is excluded. The GNU linker wrappers observe engine calls, excluding filesystem journals, metadata traffic, SSD behavior and device-level writeback. The WAL column is the expected encoded WAL size, including the 21-byte record headers.
- Space amplification is final table and MANIFEST file lengths divided by live key and value bytes. The WAL is empty. This excludes allocation rounding and temporary compaction peaks. Read amplification here counts data-block cache misses per lookup. All tested data blocks fit individually in the point cache. A miss requires a block load that Linux may serve from memory. Zero block loads still allow metadata probes.
- The benchmark counts MANIFEST replacements within each mutation. One identifies a plain flush, two identify a flush with automatic maintenance, including trivial moves. The compact samples time the full triggering mutation. They include its WAL append, flush and compaction. They cannot isolate pure merge time. Rare-event maxima are more informative than p99 within small samples.
- Results measure functional recovery on clean reopens. They establish neither power-loss behavior nor steady-state performance under simultaneous readers and writers.
