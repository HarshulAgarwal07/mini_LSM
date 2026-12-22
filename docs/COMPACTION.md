# Synchronous leveled compaction

A flush adds a sorted file to L0. L0 preserves flush order and allows overlapping keys. Each deeper level is sorted by minimum key. Within one such level, `previous.max_key < next.min_key`. The [point lookup](ARCHITECTURE.md) relies on this relationship and the order of versions across levels.

## Scheduling

After a successful nonempty flush, automatic mode computes a score for each level.

| Level | Score |
|---|---|
| L0 | File count divided by 4 |
| L1 | Total file bytes divided by 64 MiB |
| L2 and deeper | Total file bytes divided by a budget ten times the previous level's budget |

The highest score at least 1 wins. Ties favor the shallower level. One job runs in the calling thread. Further work waits for another flush or an explicit `CompactLevel(i)`. Manual mode suppresses automatic scheduling. Each job covers the entire source level. The MemTable and WAL remain untouched.

## Planning connected groups

[BuildCompactionPlan](../include/minilsm/compaction.h) sweeps the source and destination by minimum key. For L0 it sorts temporary pointers so the live flush order remains unchanged. Either level can extend the group's right edge. Endpoints are inclusive.

```text
L0    8 [B,F]          9 [J,N]             10 [X,Z]
L1    3 [A,C]   4 [E,K]   5 [M,P]   6 [R,T]
```

File 4 bridges files 8 and 9. The planner includes 3, 4, 5, 8 and 9 in one rewrite spanning A through P. File 6 stays in L1 unchanged. File 10 moves into L1 with its original ID, reader and data.

A trivial move requires exactly one source file and zero destination files in the group. Two overlapping source files require a rewrite even with an empty destination. The output size target applies only to rewrites, so a sequential workload can retain every original file.

## Rewriting a group

The merge orders records by key ascending and sequence descending. The first record for each key wins. All remaining versions of that key in the group are consumed, even if the winner is discarded.

- Emit a winning value with its original sequence.
- For a winning deletion, `MayExistBelow` binary-searches every level strictly deeper than the destination. Retain the marker if any inclusive range covers its key.
- When no deeper range covers the key, discard the marker. The group can produce zero files. Trivial moves skip these checks and preserve all records.

For example, when merging L0 into L1, a deletion for B at sequence 15 must still hide a possible B at sequence 2 in L2's [A,C] file. A range match is conservative. The engine does not probe the file to confirm membership.

The [output writer](../include/minilsm/compaction_output.h) buffers up to a target of 16 MiB of encoded records, then builds an SSTable using the known record count. Metadata adds bytes. A single oversized record receives its own file.

## Publication and cost

All groups contribute to one proposed MANIFEST. Before publication the engine opens the new readers, sorts the destination and checks for overlaps. Only after [publication](RECOVERY.md) succeeds does it retire obsolete readers and unlink their files. Cached blocks from obsolete files can remain until eviction. Fresh IDs isolate them from future reads.

Shuffled writes can overlap much of the next level. A single maintenance call may rewrite many files and stall the foreground caller. The [benchmark report](M5_BENCHMARKS.md) separates triggering mutations from ordinary writes. [Planner and merge tests](../tests/compaction_test.cpp) exercise bridges, gaps, retention and output splitting.
