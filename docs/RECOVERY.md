# Publication and recovery

MiniLSM uses a write-ahead log (WAL) for replay and a MANIFEST for the committed set of immutable tables. A recovery operation needs both. Use a dedicated directory, one caller and a consistent WAL path. A database with completed legacy SSTables and no MANIFEST cannot be opened by this version.

## Durability modes

| Operation | NONE | STANDARD | FULL |
|---|---|---|---|
| Append WAL before updating memory | Yes | Yes | Yes |
| Sync WAL on each mutation | No | No | Yes |
| Sync WAL parent on open | No | No | Yes |
| Sync table and MANIFEST files and directory entries on publication | No | Yes | Yes |
| Sync WAL after truncating it on flush | No | Yes | Yes |

`NONE` relies on buffered writes and gives no power-loss guarantee. `STANDARD` leaves acknowledged mutations vulnerable until a durable flush. `FULL` syncs the WAL before acknowledging each mutation. Persistence depends on successful sync calls and the underlying filesystem and device honoring them.

## Flush

Suppose the newest live file contains `apple=red` at sequence 40. A Put writes green at 41, then a Delete writes a tombstone at 42. The WAL holds both records. The MemTable holds only the tombstone. A flush must preserve that deletion to prevent the older red value from becoming visible.

In STANDARD and FULL the flush follows this order. NONE omits the sync operations.

1. Write the sorted MemTable to an exclusively created `sst_N.db.tmp`. Finish the filter, index and footer. Sync and close the file.
2. Rename it to `sst_N.db` without replacing an existing file. Sync the directory. Open a reader and validate its metadata.
3. Append the table metadata to L0 in a copy of the MANIFEST. Record the next sequence and file ID.
4. Write `MANIFEST.tmp`, sync and close it, replace `MANIFEST` atomically, then sync the directory. Install the new state in memory.
5. Truncate and sync the WAL, then clear the MemTable. Automatic maintenance can now run.

A surviving WAL can duplicate the last published batch. Replaying the same assignment or deletion yields the same visible value. If an application retries a read-modify-write after losing a reply, that operation could take effect twice.

## Recovery decisions

[Compaction](COMPACTION.md) replaces a set of inputs using the same MANIFEST protocol. For a merge from files 4, 5 and 6 into file 7, the following cases assume durable mode and successful earlier syncs.

| Interruption | Recovery rule |
|---|---|
| Output complete, MANIFEST unchanged | Use 4, 5 and 6. File 7 alone establishes no committed state. |
| MANIFEST renamed, directory sync pending or failed | The visible name may have changed. Its persistence across power loss is uncertain. Preserve both sets until recovery validates the published state. |
| MANIFEST and directory synced, cleanup incomplete | Use 7. Unreferenced inputs are eligible for removal. |

## Open

`MiniLSM::Open` requires a fresh instance. `RecoverTables` inventories reserved names and checks for duplicate IDs and aliases of the WAL. With no MANIFEST and no completed tables, it initializes an empty snapshot. Otherwise it loads the snapshot, checks the referenced file names and sizes, opens readers and checks each footer maximum against the next sequence. A failed validation stops recovery. Data block checksums are verified on demand.

The engine syncs the recovered directory in durable modes before cleanup. It removes recognized temporary files and unreferenced canonical tables after validating the live set. It then replays valid WAL records into the map, reopens the log for append and chooses the greater of the saved next sequence and one past the highest replayed sequence.

**Current limitation.** The stream decoder can stop for clean EOF, a partial tail or corruption. Recovery can truncate a damaged middle record and everything after it, including intact records. Checksums detect damage but cannot restore the lost suffix. Sequence exhaustion and early write-side length checks remain open.

## Failure handling and tests

Check `NeedsReopen()` after a maintenance failure. Errors during a mutation or publication can block future writes. A failed automatic compaction after a successful flush is logged independently. A failed unlink after publication can leave an orphan for a later open.

[MANIFEST tests](../tests/manifest_test.cpp) inject file and directory sync failures. [Integration tests](../tests/integrity_test.cpp) cover interruption, reopen, compaction and cleanup. They exercise specific failure states. Device-level power-loss behavior remains unverified.
