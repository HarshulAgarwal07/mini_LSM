# MiniLSM development status

The engine runs on one calling thread. M1–M5 describe the features in this checkout. Performance measurements apply to the workload and revision shown in each report.

| Milestone | Delivered | Evidence |
|---|---|---|
| M1 · Logging and recovery | CRC32C records, WAL replay, POSIX file operations and three sync modes | [Recovery](RECOVERY.md), [file tests](../tests/writable_file_test.cpp) |
| M2 · Allocation | Standalone aligned Arena with bulk reset. The MemTable still uses `std::map`. | [Allocator](../include/minilsm/arena.h), [measurements](BENCHMARKS.md) |
| M3 · Table format and reads | Checksummed blocks, sparse index, Bloom filters and shared LRU cache | [File format](FILE_FORMAT.md), [table tests](../tests/ss_table_test.cpp) |
| M4 · Range scans | Ordered iterators, heap merge, version resolution and half-open scans | [Architecture](ARCHITECTURE.md), [scan tests](../tests/scan_test.cpp) |
| M5 · Leveled compaction | MANIFEST publication, overlap planning, tombstone retention and synchronous scheduling | [Compaction](COMPACTION.md), [benchmarks](M5_BENCHMARKS.md) |

## M6 · Reliability and performance validation

Planned work remains single-threaded.

- Run at least 100,000 seeded mixed operations against a `std::map` reference. Check point lookups and ordered scans across flushes, compactions and restarts. Preserve failing seeds and operation traces.
- Resolve WAL replay ambiguity between clean EOF, incomplete tails and corruption. Check write-side record lengths and sequence exhaustion.
- Exercise failures around sync, rename, publication and WAL truncation. Verify recoverable values and deletions after reopening and appending again.
- Run the sanitizer and Release suites. Document larger-than-cache results, amplification, tail latency and the limits of the recovery tests.

Concurrent readers, background maintenance and snapshot management remain outside this scope.
