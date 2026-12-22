# Engine architecture

[MiniLSM](../include/minilsm/mini_lsm.h) stores the latest mutation for each key. Keys and values are byte strings. String ordering determines the on-disk sort order, index separators and scan bounds.

```text
Put / Delete                Get                        Scan
     │                       │                           │
     ▼                       ▼                           ▼
    WAL ──► ordered MemTable lookup                memory iterator
                 │           │ miss                      │
               Flush         ▼                           │
                 │    L0 newest first              table iterators
                 ▼    L1+ range search                   │
                L0           │                           ▼
                 │           ▼                       heap merge
             compact    table reader                     │
                 ▼           │                           ▼
              L1, L2…   block lookup              live sorted pairs
```

The MANIFEST selects the live files for both read paths. An in-memory hash map associates each file ID with an open reader. File IDs identify immutable contents. Sequence numbers order mutations, independently of which file holds them.

## Updates and flushes

A mutation receives a sequence number, appends to the WAL and replaces the MemTable entry for its key. A delete stores a tombstone. Ordered map traversal gives the builder strictly increasing keys. Repeated updates to one key produce several WAL records but only one MemTable entry.

At 1,000 distinct entries a flush runs in the calling thread. A manual `Flush()` can publish a smaller table. This threshold bounds neither memory in bytes nor the WAL length. The [Arena](../include/minilsm/arena.h) is an independent allocation experiment. See [recovery](RECOVERY.md) for the publication order.

## Point reads

A live entry returns its value. A tombstone ends the search with an absent result. Only a missing entry allows an older source to answer.

1. Look in the MemTable.
2. Inspect L0 from newest to oldest, skipping ranges that exclude the key.
3. In each deeper level, find the first table whose maximum is at least the key. Reject it if its minimum exceeds the key. Disjoint ranges allow at most one candidate in each such level.
4. For every candidate, use the reader's upper bound and optional Bloom filter before searching its sparse index. Read the first block whose last key is at least the target. Decode in order until a match, larger key or exhaustion.

For example, a lookup for F in a level with [A,D] and [G,K] reaches [G,K] by maximum key. Its minimum excludes F. The lookup can continue in the next level.

The [block cache](../include/minilsm/block_cache.h) uses the file ID and block offset as its key. A list tracks recency and a hash map indexes the list. `CacheStats()` reports hits, misses, evictions and serialized block bytes. A miss may still hit the Linux page cache. The byte budget excludes indexes, filters and container overhead.

## Range scans

`Scan(start, end)` returns an empty vector when `start >= end`. Otherwise a table participates when `max_key >= start` and `min_key < end`. A point filter cannot exclude an entire range based on the absence of the start key.

The [merging iterator](../include/minilsm/merging_iterator.h) seeks each child to the start. The heap orders heads by key ascending, sequence descending, then child index. Advancing replaces just the winning head. For each key the scan emits the newest value unless it is deleted, then skips all remaining versions. The raw merge also serves [compaction](COMPACTION.md), which can retain deletion records.

Each participating SSTable iterator owns its current validated block and bypasses the point cache. Views into a block can expire on advance. The scan copies the current key before skipping duplicates and returns owning strings. Memory includes the entire result, one active block per participating table and the heap.
