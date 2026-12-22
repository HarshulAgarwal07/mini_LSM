# On-disk formats

All widths below are in bytes. Integers are unsigned and encoded in native byte order. Keys and values are length-delimited byte strings. Files cannot be assumed portable across endianness. CRC32C covers the preceding bytes of each checksummed structure, except for the record format where the checksum comes first.

## WAL and data records

[record_codec.h](../include/minilsm/record_codec.h) defines a 21-byte header shared by WAL and SSTable records.

```text
CRC32C    type    sequence    key length    value length    key    value
   4        1         8            4              4          K       V
          └──────────────────── checksum coverage ────────────────────┘
```

Type 1 is a Put. Type 0 is a Delete with an empty value. A Put may itself contain an empty value. The decoders limit each key and value to 64 MiB. See [recovery limits](RECOVERY.md) for the outstanding write-side checks.

The WAL concatenates records in arrival order. Within each table, records have strictly increasing keys. The sequence field preserves mutation order independently of key order.

## SSTable

[ss_table.h](../include/minilsm/ss_table.h) writes the following regions in order.

| Region | Encoding |
|---|---|
| Data blocks | One or more records followed by a 4-byte block CRC. Target payload is 4 KiB. One large record can occupy a block alone. |
| Optional Bloom filter | Version 1 in one byte, bit array, 4-byte CRC. The builder budgets ten bits per expected key with an eight-byte minimum array. Seven probes include tombstone keys. |
| Sparse index | 4-byte count, one entry per block, 4-byte CRC. Each entry holds key length (4), last key, block offset (8) and block size (8). |
| Footer | Fixed 56 bytes at the end of the file. |

Offsets are measured from byte zero. Block sizes include the stored checksum. A footer handle stores an 8-byte offset followed by an 8-byte size.

| Footer offset | Field | Width |
|---:|---|---:|
| 0 | Magic `0x4D494E494C534D31` | 8 |
| 8 | Version 1 | 4 |
| 12 | Index handle | 16 |
| 28 | Filter handle, both fields zero if absent | 16 |
| 44 | Maximum record sequence | 8 |
| 52 | CRC32C | 4 |

A reader validates the footer and loads the filter and index into memory. A block handle is checked before use. Data blocks are validated on demand.

## MANIFEST

[manifest.h](../include/minilsm/manifest.h) serializes one complete snapshot. Levels appear in order starting at L0. Empty levels have a table count of zero.

```text
magic (8) | version (4) | next sequence (8)
has next file ID (1) | next file ID (8, present only if flag = 1)
level count (4)
    for each level
        table count (4)
        for each table
            ID (8) | min length (4) | max length (4) | file size (8)
            min key bytes | max key bytes
CRC32C (4)
```

The magic is `0x4D414E4946455354` and the version is 1. A zero ID-present flag signals exhaustion. With a next ID and zero levels, the snapshot is 37 bytes. Each table adds 24 fixed bytes plus its two keys. The saved next sequence survives rewrites that discard the highest-sequence tombstone.

Only the published MANIFEST selects active files. See [publication and recovery](RECOVERY.md) for the role of temporary files.
