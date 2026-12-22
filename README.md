# MiniLSM

MiniLSM is a single-threaded, header-only C++17 key-value storage engine for Linux. It appends mutations to a write-ahead log, buffers updates in an ordered map and flushes sorted records to immutable SSTables. It supports point lookups, half-open range scans and synchronous leveled compaction.

**Status** — Experimental. Each key exposes its latest value. There are no transactions, snapshots, background workers or concurrent database handles. See [recovery guarantees and limitations](docs/RECOVERY.md) before storing data.

## Example

Use a dedicated working directory for each database. The engine stores `MANIFEST` and `sst_*.db` in the **current working directory**, even when the WAL path points elsewhere. Keep the directory and WAL together across restarts.

```cpp
#include "minilsm/mini_lsm.h"
#include <string>

int main() {
    MiniLSM db(SyncMode::FULL);
    db.Open("wal.log");
    db.Put("apple", "red");
    db.Put("pear", "green");
    db.Flush();

    db.Delete("apple");
    std::string value;
    const bool found = db.Get("apple", value);   // false
    const auto rows = db.Scan("apple", "plum");  // pear, green
    return !found && rows.size() == 1 ? 0 : 1;
}
```

The include directory is `include/`. Applications link against Google CRC32C. The supplied executables run tests and benchmarks.

## Build and test

From the checkout root on Ubuntu or WSL2, use Git, CMake 3.21 or newer, Ninja, Clang and the Clang sanitizer runtime. The first configure fetches Google CRC32C at the revision pinned in [CMakeLists.txt](CMakeLists.txt).

```bash
cmake --preset debug
cmake --build --preset debug
ctest --preset debug --output-on-failure

cmake --preset release
cmake --build --preset release
ctest --preset release --output-on-failure
```

Debug enables AddressSanitizer and UndefinedBehaviorSanitizer. **Run tests through CTest.** The integrity executable removes matching database files in its working directory.

## How the engine works

| Operation | Behavior |
|---|---|
| `Put` / `Delete` | Append a WAL record, update the MemTable and flush at 1,000 distinct keys. A deletion stores a tombstone. |
| `Get` | Check memory, overlapping L0 tables newest first, then at most one candidate per deeper level. |
| `Scan(start, end)` | Merge sorted iterators, resolve versions and return an owning vector of live pairs in `[start, end)`. |
| `Flush` | Build a new L0 file, publish the file set through the MANIFEST, then truncate the WAL. |
| `CompactLevel(i)` | Move or merge level i into level i + 1. Automatic scheduling runs at most one job after a nonempty flush. |

The constructor defaults to `SyncMode::NONE`, a 4 MiB point cache and `CompactionMode::AUTOMATIC`. Choose `STANDARD` for synchronized flushes and compactions or `FULL` to also sync each WAL mutation. A zero cache budget disables caching. See [architecture](docs/ARCHITECTURE.md), [file formats](docs/FILE_FORMAT.md) and [compaction](docs/COMPACTION.md).

## Performance

On 256,000 shuffled unique keys with 1,024-byte values, automatic compaction improved point lookup throughput while increasing synchronous write costs.

| Median rate | Scheduling disabled | Automatic |
|---|---:|---:|
| Successful lookups/s | 47,549 | 192,382 |
| Mutations/s | 199,855 | 27,567 |

Three Release runs per policy on an i5-1135G7, WSL2 ext4, warm Linux page cache, 4 MiB engine cache and `NONE` sync. These measurements include foreground maintenance. The [compaction report](docs/M5_BENCHMARKS.md) covers latency, amplification, other workloads and raw data. [Benchmark history](docs/BENCHMARKS.md) records the earlier controls.

Run each benchmark in a fresh, empty directory. From the checkout root after a Release build, use the following for a point workload and an overlapping scan workload.

```bash
root="$PWD"
run=$(mktemp -d "$root/build/point.XXXXXX") && (cd "$run" && "$root/build/release/bench" NONE 4194304)
run=$(mktemp -d "$root/build/scan.XXXXXX") && (cd "$run" && "$root/build/release/scan_bench" overlap)
```

The examples leave their databases in the generated directories under `build/`. The point benchmark accepts `NONE`, `STANDARD` or `FULL` and an optional cache size in bytes. Scan layouts are `distinct`, `single` and `overlap`. The scan harness defaults to `manual` scheduling and also accepts `auto` or `drain` as its second argument.

## Repository

- [Engine headers](include/minilsm/) and [test suites](tests/)
- [Benchmark harnesses](benchmarks/) and [measurement data](docs/m5/)
- [Milestones and remaining reliability work](docs/ROADMAP.md)
