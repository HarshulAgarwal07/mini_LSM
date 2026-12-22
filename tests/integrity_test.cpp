#include "minilsm/mini_lsm.h"
#include<iostream>
#include<cassert>
#include<fstream>
#include<filesystem>

//TESTS
namespace fs = std::filesystem;

void CleanTestFiles() {
    fs::remove("test_wal.log");
    fs::remove("MANIFEST");
    fs::remove("MANIFEST.tmp");
    for (const auto& entry : fs::directory_iterator(".")) {
        std::string name = entry.path().filename().string();
        if (name.rfind("sst_", 0) == 0 && name.size() > 7 &&
            name.compare(name.size() - 3, 3, ".db") == 0) {
            fs::remove(entry.path());
        }
    }
}

void FlipByte(const std::string& path, std::streamoff offset, uint8_t mask = 0xFF) {
    std::fstream f(path, std::ios::in | std::ios::out | std::ios::binary);
    assert(f.is_open());

    f.seekg(offset);
    char byte = 0;
    f.read(&byte, 1);
    assert(f);

    byte ^= static_cast<char>(mask);
    f.seekp(offset);
    f.write(&byte, 1);
    f.flush();
}

int main() {
    std::string val;

    // --- TEST 1: Payload Bit-Flip in WAL ---
    CleanTestFiles();
    {
        MiniLSM db;
        db.Open("test_wal.log");
        db.Put("k1", "alpha");
        db.Put("k2", "beta");
        db.Put("k3", "gamma");
    }
    // Corrupt the very last byte of WAL (inside k3's value "gamma")
    FlipByte("test_wal.log", static_cast<std::streamoff>(fs::file_size("test_wal.log") - 1));
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(db.Get("k1", val) && val == "alpha");
        assert(db.Get("k2", val) && val == "beta");
        assert(!db.Get("k3", val)); // rejected by CRC32C
        std::cout << "[PASS] Test 1: WAL payload bit-flip rejected\n";
    }

    // --- TEST 2: Header Bit-Flip (type byte: Put 1 -> Delete 0) ---
    // Assumes layout: [crc(4) | type(1) | seq(8) | klen(4) | vlen(4) | key | val]
    CleanTestFiles();
    {
        MiniLSM db;
        db.Open("test_wal.log");
        db.Put("k1", "v1"); // 21 + 2 + 2 = 25 bytes (offsets 0..24)
        db.Put("k1", "v2"); // starts at offset 25; type byte is at 25 + 4 = 29
    }
    // Flip bit 0 of record 2's type byte (turns Put=1 into Delete=0)
    FlipByte("test_wal.log", 29, 0x01);
    {
        MiniLSM db;
        db.Open("test_wal.log");
        // If CRC didn't cover `type`, record 2 would look like Delete("k1") and return false.
        // Because CRC covers the header, record 2 is rejected and "v1" survives.
        assert(db.Get("k1", val) && val == "v1");
        std::cout << "[PASS] Test 2: WAL header (type) bit-flip rejected\n";
    }

    // --- TEST 3: Header Bit-Flip (seq_num byte) ---
    CleanTestFiles();
    {
        MiniLSM db;
        db.Open("test_wal.log");
        db.Put("k1", "v1"); // offsets 0..24
        db.Put("k2", "v2"); // starts at 25; seq_num starts at 25 + 5 = 30
        db.Put("k3", "v3");
    }
    FlipByte("test_wal.log", 30, 0x01);
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(db.Get("k1", val) && val == "v1");
        assert(!db.Get("k2", val)); // CRC catches tampered seq_num
        assert(!db.Get("k3", val)); // replay stops at corruption boundary
        std::cout << "[PASS] Test 3: WAL header (seq_num) bit-flip rejected\n";
    }

    // --- TEST 4: Mid-Record Truncation (Simulated Crash) ---
    CleanTestFiles();
    {
        MiniLSM db;
        db.Open("test_wal.log");
        db.Put("k1", "one");
        db.Put("k2", "two");
        db.Put("k3", "three");
    }
    // Chop off the last 3 bytes of k3
    fs::resize_file("test_wal.log", fs::file_size("test_wal.log") - 3);
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(db.Get("k1", val) && val == "one");
        assert(db.Get("k2", val) && val == "two");
        assert(!db.Get("k3", val));
        std::cout << "[PASS] Test 4: Truncated WAL tail rejected\n";
    }

    // --- TEST 5: Bit-Flip Inside an SSTable ---
    CleanTestFiles();
    {
        MiniLSM db;
        db.Open("test_wal.log");
        db.Put("apple", "red");
        db.Put("banana", "yellow");
        db.Flush(); // writes sst_0.db regardless of FLUSH_THRESHOLD
    }
    // Corrupt the first record's value, leaving the footer and index intact.
    FlipByte("sst_0.db", 21 + 5);
    {
        MiniLSM db;
        db.Open("test_wal.log");
        try {
            db.Get("banana", val);
            assert(false && "A corrupt block must fail even for another key in it");
        } catch (const std::runtime_error&) {}
        std::cout << "[PASS] Test 5: Corrupt SSTable block rejected during lookup\n";
    }

    // --- TEST 6: Torn-Tail Truncation Survives Subsequent Writes & Restart ---
    CleanTestFiles();
    {
        MiniLSM db;
        db.Open("test_wal.log");
        db.Put("k1", "one");
        db.Put("k2", "two");
        db.Put("k3", "three");
    }
    // Simulate crash mid-write of k3
    fs::resize_file("test_wal.log", fs::file_size("test_wal.log") - 3);

    // Restart 1: recovers k1 & k2, truncates torn k3, then appends k4
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(db.Get("k1", val) && val == "one");
        assert(db.Get("k2", val) && val == "two");
        assert(!db.Get("k3", val));

        db.Put("k4", "four");
    }

    // Restart 2: k4 MUST survive (fails if torn k3 was not truncated!)
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(db.Get("k1", val) && val == "one");
        assert(db.Get("k2", val) && val == "two");
        assert(!db.Get("k3", val));
        assert(db.Get("k4", val) && val == "four");
        std::cout << "[PASS] Test 6: Torn tail truncated; subsequent writes survive restart\n";
    }

    // --- TEST 7: Flush, reuse the truncated WAL, and recover a tombstone ---
    CleanTestFiles();
    {
        MiniLSM db;
        db.Open("test_wal.log");
        db.Put("a", "old");
        db.Put("b", "keep");
        db.Flush();
        assert(fs::file_size("test_wal.log") == 0);
        db.Delete("a");
        db.Put("c", "new");
    }
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(!db.Get("a", val));
        assert(db.Get("b", val) && val == "keep");
        assert(db.Get("c", val) && val == "new");
        db.Flush();
    }
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(!db.Get("a", val));
        assert(db.Get("c", val) && val == "new");
        std::cout << "[PASS] Test 7: WAL reuse and tombstone recovery\n";
    }

    // --- TEST 8: A name collision must preserve the SST and pending WAL ---
    CleanTestFiles();
    {
        MiniLSM db;
        db.Open("test_wal.log");
        db.Put("a", "pending");
        const auto wal_size = fs::file_size("test_wal.log");
        assert(wal_size > 0);
        {
            std::ofstream existing("sst_0.db", std::ios::binary);
            existing << "sentinel";
        }
        try {
            db.Flush();
            assert(false && "Flush should reject a name collision");
        } catch (const std::system_error& e) {
            assert(e.code().value() == EEXIST);
        }
        for (int operation = 0; operation < 3; ++operation) {
            try {
                if (operation == 0) db.Put("b", "blocked");
                if (operation == 1) db.Delete("a");
                if (operation == 2) db.Flush();
                assert(false && "Failed flush must block further writes");
            } catch (const std::system_error&) {
                throw;  // A second filesystem failure is not a sticky rejection.
            } catch (const std::runtime_error&) {}
        }
        assert(fs::file_size("test_wal.log") == wal_size);
        assert(db.Get("a", val) && val == "pending");
        std::ifstream existing("sst_0.db", std::ios::binary);
        std::string bytes;
        std::getline(existing, bytes);
        assert(bytes == "sentinel");
    }
    fs::remove("sst_0.db");
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(db.Get("a", val) && val == "pending");
        assert(!fs::exists("sst_0.db.tmp"));
        db.Flush();
        std::cout << "[PASS] Test 8: SST collision preserves pending WAL\n";
    }

    // Manifest ordering, sparse IDs above INT64_MAX, and exact temp cleanup.
    CleanTestFiles();
    {
        MiniLSM db(SyncMode::STANDARD);
        db.Open("test_wal.log");
        db.Put("k", "old");
        db.Flush();
        db.Put("k", "new");
        db.Flush();
    }
    fs::rename("sst_0.db", "sst_99.db");
    fs::rename("sst_1.db", "sst_10000000000000000000.db");
    {
        auto m = Manifest::Load();
        m.levels[0][0].sstable_id = 99;
        m.levels[0][1].sstable_id = 10000000000000000000ULL;
        m.next_sst_id = 10000000000000000001ULL;
        m.Publish(true);
    }
    std::ofstream("sst_10000000000000000001.db.tmp") << "partial";
    std::ofstream("sst_12x.db.tmp") << "unrelated";
    {
        MiniLSM db(SyncMode::FULL, BlockCache::DEFAULT_CAPACITY, CompactionMode::MANUAL);
        db.Open("test_wal.log");
        assert(db.Get("k", val) && val == "new");
        assert(!fs::exists("sst_10000000000000000001.db.tmp"));
        assert(fs::exists("sst_12x.db.tmp"));
        db.Put("another", "value");
        db.Flush();
        assert(fs::exists("sst_10000000000000000001.db"));
        db.Delete("k");
        db.Flush();
        assert(fs::exists("sst_10000000000000000002.db"));
    }
    fs::remove("sst_12x.db.tmp");
    std::cout << "[PASS] Test 9: Sparse unsigned IDs and temporary file cleanup\n";

    fs::rename("sst_10000000000000000002.db", "sst_18446744073709551615.db");
    {
        auto m = Manifest::Load();
        m.levels[0].back().sstable_id = UINT64_MAX;
        m.next_sst_id.reset();
        m.Publish(true);
    }
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(!db.Get("k", val));
        db.Put("pending", "keep");
        try {
            db.Flush();
            assert(false && "Exhausted ID space must not wrap");
        } catch (const std::overflow_error&) {}
        assert(!fs::exists("sst_0.db"));
        assert(fs::file_size("test_wal.log") > 0);
    }
    fs::rename("sst_18446744073709551615.db", "sst_18446744073709551616.db");
    {
        MiniLSM db;
        try {
            db.Open("test_wal.log");
            assert(false && "Out-of-range numeric filename must fail recovery");
        } catch (const std::overflow_error&) {}
    }
    CleanTestFiles();
    std::cout << "[PASS] Test 10: SST ID exhaustion and overflow\n";

    // --- TEST 11: Metadata corruption must stop recovery before writes ---
    {
        MiniLSM db;
        db.Open("test_wal.log");
        db.Put("key", "one");
        db.Flush();
        db.Put("pending", "two");
    }
    const auto wal_bytes = fs::file_size("test_wal.log");
    const auto length = fs::file_size("sst_0.db");
    const auto footer_start = static_cast<std::streamoff>(length - Footer::FOOTER_SIZE);
    for (auto pos : {footer_start - 1, footer_start}) {
        FlipByte("sst_0.db", pos);
        MiniLSM db;
        try {
            db.Open("test_wal.log");
            assert(false && "Index or footer corruption must fail Open");
        } catch (const std::runtime_error&) {}
        try {
            db.Put("blocked", "write");
            assert(false && "Failed recovery must disable writes");
        } catch (const std::runtime_error&) {}
        assert(fs::file_size("test_wal.log") == wal_bytes && wal_bytes > 0);
        FlipByte("sst_0.db", pos);
    }
    std::cout << "[PASS] Test 11: Corrupt index and footer block recovery and writes\n";

    // --- TEST 12: Never fall back to an older value on a damaged tombstone ---
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(db.Get("pending", val) && val == "two");
        db.Delete("key");
        db.Flush();
        assert(!db.Get("key", val));
    }
    FlipByte("sst_1.db", 4);
    {
        MiniLSM db;
        db.Open("test_wal.log");
        try {
            db.Get("key", val);
            assert(false && "Corruption must propagate instead of returning an older value");
        } catch (const std::runtime_error&) {}
    }
    CleanTestFiles();
    std::cout << "[PASS] Test 12: Corrupt tombstone cannot resurrect older value\n";

    // --- TEST 13: Sequence recovery must consider every footer and the WAL ---
    {
        MiniLSM db;
        db.Open("test_wal.log");
        db.Put("b", "first");
        db.Flush();
        db.Put("a", std::string(5000, 'x'));
        db.Flush();
    }
    // Swap numeric order for disjoint keys so the highest sequence is in the older file.
    fs::rename("sst_0.db", "sst_2.db");
    {
        auto m = Manifest::Load();
        m.levels[0][0].sstable_id = 2;
        m.next_sst_id = 3;
        m.Publish(false);
    }
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(db.Get("a", val) && val == std::string(5000, 'x'));
        db.Put("c", "wal");
    }
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(db.Get("c", val) && val == "wal");
        db.Put("d", "new");
        db.Flush();
        assert(SSTableReader("sst_3.db").MaxSeq() == 4);
    }
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(db.Get("b", val) && val == "first");
        assert(db.Get("d", val) && val == "new");
    }
    CleanTestFiles();
    std::cout << "[PASS] Test 13: All footer and WAL sequences survive restarts\n";

    // 14. Fail after publishing the SSTable but before replacing the manifest.
    {
        MiniLSM db(SyncMode::STANDARD);
        db.Open("test_wal.log");
        db.Put("key", "old");
        db.Flush();
        db.Delete("key");
        db.Put("pending", "keep");
        std::ofstream("MANIFEST.tmp") << "abandoned";
        try {
            db.Flush();
            assert(false && "Exclusive temporary manifest creation should fail");
        } catch (const std::system_error&) {}
        assert(fs::exists("sst_1.db") && fs::file_size("test_wal.log") > 0);
        assert(Manifest::Load().levels[0].size() == 1);
        try {
            db.Put("blocked", "write");
            assert(false && "Failed publication should block writes");
        } catch (const std::runtime_error&) {}
    }
    {
        MiniLSM db(SyncMode::STANDARD);
        db.Open("test_wal.log");
        assert(!fs::exists("sst_1.db") && !fs::exists("MANIFEST.tmp"));
        assert(!db.Get("key", val) && db.Get("pending", val) && val == "keep");
        fs::copy_file("test_wal.log", "before-truncate.log");
        db.Flush();
    }
    // Recreate the state after manifest publication but before WAL truncation.
    fs::rename("before-truncate.log", "test_wal.log");
    {
        MiniLSM db(SyncMode::STANDARD);
        db.Open("test_wal.log");
        assert(!db.Get("key", val) && db.Get("pending", val) && val == "keep");
        assert(db.Scan("", "z").size() == 1);
        db.Put("appended", "new");
        db.Flush();
        assert(SSTableReader("sst_2.db").MaxSeq() == 4);
    }
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(!db.Get("key", val) && db.Get("appended", val) && val == "new");
        db.Put("wal", "saved");
    }
    std::cout << "[PASS] Test 14: Interrupted flush on both sides of publication\n";

    // 15. Validate the live set before cleaning up or modifying the WAL.
    fs::copy_file("sst_0.db", "sst_99.db");
    std::ofstream("MANIFEST.tmp") << "partial";
    const auto saved_size = fs::file_size("test_wal.log");
    auto reject_open = [&] {
        MiniLSM db;
        try {
            db.Open("test_wal.log");
            assert(false && "Expected recovery failure");
        } catch (const std::runtime_error&) {}
        assert(fs::exists("sst_99.db") && fs::exists("MANIFEST.tmp"));
        assert(fs::file_size("test_wal.log") == saved_size);
    };
    fs::rename("MANIFEST", "saved.manifest");
    reject_open();
    fs::rename("saved.manifest", "MANIFEST");
    FlipByte("MANIFEST", 0);
    reject_open();
    FlipByte("MANIFEST", 0);
    fs::rename("sst_2.db", "saved.table");
    reject_open();
    fs::rename("saved.table", "sst_2.db");
    {
        auto m = Manifest::Load();
        ++m.levels[0].back().table_size;
        fs::remove("MANIFEST.tmp");
        m.Publish(false);
        std::ofstream("MANIFEST.tmp") << "partial";
        reject_open();
    }
    CleanTestFiles();
    std::cout << "[PASS] Test 15: Invalid recovery state preserves files\n";

    // 16. A compaction can leave no tables but both counters must survive.
    {
        Manifest m;
        m.next_seq = 15001;
        m.next_sst_id = 43;
        m.Publish(true);
        MiniLSM db(SyncMode::FULL);
        db.Open("test_wal.log");
        db.Put("x", "v");
        db.Flush();
        assert(SSTableReader("sst_43.db").MaxSeq() == 15001);
    }
    {
        auto m = Manifest::Load();
        m.levels.resize(2);
        m.levels[1].swap(m.levels[0]);
        m.Publish(true);
        MiniLSM db;
        db.Open("test_wal.log");
        assert(db.Get("x", val) && val == "v");
        db.Delete("x");
        db.Flush();
    }
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(!db.Get("x", val) && db.Scan("", "z").empty());
    }
    CleanTestFiles();
    std::cout << "[PASS] Test 16: Empty database counters and L0 tombstone over L1\n";

    // 17. Exercise L1 gaps and misses with older values below an empty level.
    {
        MiniLSM db(SyncMode::NONE, BlockCache::DEFAULT_CAPACITY, CompactionMode::MANUAL);
        db.Open("test_wal.log");
        assert(!db.Get("A", val));
        db.Put("B", "old");
        db.Put("F", "gap");
        db.Put("H", "inside");
        db.Put("ZZ", "past");
        db.Flush();
        db.Put("A", "first");
        db.Delete("B");
        db.Put("D", "last");
        db.Flush();
        db.Put("G", "left");
        db.Put("K", "right");
        db.Flush();
        db.Put("Z", "single");
        db.Flush();
    }
    {
        auto m = Manifest::Load();
        m.levels.resize(4);
        auto& l0 = m.levels[0];
        m.levels[3].push_back(l0.front());
        m.levels[1].assign(l0.begin() + 1, l0.end());
        l0.clear();
        m.Publish(false);
    }
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(!db.Get("", val));
        assert(db.Get("A", val) && val == "first");
        assert(!db.Get("B", val));
        assert(db.Get("D", val) && val == "last");
        assert(db.Get("F", val) && val == "gap");
        assert(db.Get("G", val) && val == "left");
        assert(db.Get("H", val) && val == "inside");
        assert(db.Get("K", val) && val == "right");
        assert(!db.Get("L", val));
        assert(db.Get("Z", val) && val == "single");
        assert(db.Get("ZZ", val) && val == "past");
        assert(!db.Get("ZZZ", val));
    }
    std::cout << "[PASS] Test 17: Leveled lookup boundaries, gaps, misses and tombstones\n";

    // 18. Reuse the L1/L3 fixture. L0 overrides a value and hides another.
    {
        MiniLSM db;
        db.Open("test_wal.log");
        db.Put("F", "updated");
        db.Delete("H");
        db.Flush();
        using Rows = std::vector<std::pair<std::string, std::string>>;
        assert(db.Scan("A", "G") == Rows({{"A", "first"}, {"D", "last"}, {"F", "updated"}}));
        assert(db.Scan("D", "Z") == Rows({{"D", "last"}, {"F", "updated"},
                                          {"G", "left"}, {"K", "right"}}));
        assert(db.Scan("L", "Z").empty());
        assert(db.Scan("K", "ZZ") == Rows({{"K", "right"}, {"Z", "single"}}));
        db.Put("Z", "newer");
        db.Flush();
    }
    // An unnecessary seek into either Z table would read a damaged block.
    FlipByte("sst_3.db", 0);
    FlipByte("sst_5.db", 0);
    {
        MiniLSM db;
        db.Open("test_wal.log");
        const auto rows = db.Scan("H", "Z");
        assert(rows.size() == 1 && rows.front().first == "K");
        try {
            db.Scan("Z", "ZZ");
            assert(false && "Overlapping corrupt blocks must fail the scan");
        } catch (const std::runtime_error&) {}
    }
    CleanTestFiles();
    std::cout << "[PASS] Test 18: Leveled scans skip tables at the exclusive end\n";

    // 19. A destination bridge, an untouched table, a trivial move and a second merge.
    {
        MiniLSM db(SyncMode::FULL, BlockCache::DEFAULT_CAPACITY, CompactionMode::MANUAL);
        db.Open("test_wal.log");
        db.CompactLevel(0);
        db.Put("C", "old");
        db.Put("I", "old");
        db.Flush(); // 0
        db.Put("M", "untouched");
        db.Flush(); // 1
        db.CompactLevel(0);
        assert(Manifest::Load().next_sst_id == 2);

        db.Put("X", "move");
        db.Flush(); // 2
        db.Put("H", "h");
        db.Delete("I");
        db.Put("K", "k");
        db.Flush(); // 3
        db.Put("A", "a");
        db.Put("C", "new");
        db.Put("D", "d");
        db.Flush(); // 4
        db.Put("Z", "old");
        db.Flush(); // 5
        db.Put("Z", "new");
        db.Flush(); // 6
        db.Put("pending", "wal");
        const auto before = db.Scan("", "zz");
        const auto wal_size = fs::file_size("test_wal.log");
        db.CompactLevel(0);
        const auto m = Manifest::Load();
        assert(m.levels[0].empty() && m.next_sst_id == 9);
        const auto& l1 = m.levels[1];
        assert(l1.size() == 4 && l1[0].sstable_id == 7 && l1[1].sstable_id == 1);
        assert(l1[2].sstable_id == 2 && l1[3].sstable_id == 8);
        assert(db.Scan("", "zz") == before && fs::file_size("test_wal.log") == wal_size);
        assert(db.Get("C", val) && val == "new" && !db.Get("I", val));
        for (int id : {0, 3, 4, 5, 6}) assert(!fs::exists("sst_" + std::to_string(id) + ".db"));
        db.CompactLevel(1);
        assert(db.Scan("", "zz") == before && Manifest::Load().next_sst_id == 9);
    }
    {
        MiniLSM db(SyncMode::STANDARD);
        db.Open("test_wal.log");
        assert(db.Get("pending", val) && val == "wal");
        db.Flush();
        db.Put("C", "override");
        db.Flush();
        db.Delete("C");
        db.Flush();
        db.CompactLevel(0);
        assert(!db.Get("C", val)); // L1 tombstone shields the older value in L2.
        db.CompactLevel(1);
        assert(!db.Get("C", val));
        db.Put("later", "added");
    }
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(db.Get("later", val) && val == "added" && !db.Get("C", val));
        assert(db.Get("X", val) && val == "move" && db.Get("Z", val) && val == "new");
    }
    CleanTestFiles();
    std::cout << "[PASS] Test 19: Whole-plan publication, trivial moves and deeper compaction\n";

    // 20. The second group fails after the first writes an output. Neither is committed.
    {
        MiniLSM db(SyncMode::STANDARD, BlockCache::DEFAULT_CAPACITY, CompactionMode::MANUAL);
        db.Open("test_wal.log");
        for (const auto& key : {"A", "Z"}) {
            db.Put(key, "old");
            db.Flush();
            db.Put(key, "new");
            db.Flush();
        }
        const auto before = Manifest::Load().Encode();
        std::ofstream("sst_5.db.tmp") << "collision";
        try {
            db.CompactLevel(0);
            assert(false && "Expected second group to fail");
        } catch (const std::system_error&) {}
        assert(Manifest::Load().Encode() == before && fs::exists("sst_4.db"));
        assert(db.Get("A", val) && val == "new" && db.Get("Z", val) && val == "new");
        try {
            db.Put("blocked", "write");
            assert(false);
        } catch (const std::runtime_error&) {}
    }
    {
        MiniLSM db(SyncMode::STANDARD);
        db.Open("test_wal.log");
        assert(!fs::exists("sst_4.db") && !fs::exists("sst_5.db.tmp"));
        std::ofstream("MANIFEST.tmp") << "collision";
        try {
            db.CompactLevel(0);
            assert(false && "Expected publication to fail");
        } catch (const std::system_error&) {}
        assert(Manifest::Load().levels[0].size() == 4);
        for (int id = 0; id < 6; ++id) assert(fs::exists("sst_" + std::to_string(id) + ".db"));
    }
    {
        MiniLSM db(SyncMode::STANDARD);
        db.Open("test_wal.log");
        db.CompactLevel(0);
        assert(db.Get("A", val) && val == "new" && db.Get("Z", val) && val == "new");
        db.Delete("A");
        db.Delete("Z");
        db.Flush();
        db.CompactLevel(0);
        const auto m = Manifest::Load();
        assert(m.levels[0].empty() && m.levels[1].empty() && m.next_sst_id == 7);
        assert(m.next_seq == 7 && db.Scan("", "zz").empty());
    }
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(!db.Get("A", val) && !db.Get("Z", val));
        db.Put("new", "v");
        db.Flush();
        assert(SSTableReader("sst_7.db").MaxSeq() == 7);
    }
    CleanTestFiles();
    std::cout << "[PASS] Test 20: Compaction failure recovery and empty output\n";

    // 21. The fourth nonempty flush schedules L0. A manual call still works.
    {
        MiniLSM db(SyncMode::STANDARD);
        db.Open("test_wal.log");
        for (int i = 0; i < 3; ++i) {
            db.Put("key", std::to_string(i));
            db.Flush();
        }
        db.Flush();
        assert(Manifest::Load().levels[0].size() == 3);
        db.Put("key", "winner");
        db.Flush();
        const auto m = Manifest::Load();
        assert(m.levels.size() == 2 && m.levels[0].empty() && m.levels[1].size() == 1);
        assert(!db.NeedsReopen() && db.Get("key", val) && val == "winner");
        db.CompactLevel(1);
        assert(Manifest::Load().levels[2].size() == 1);
    }
    CleanTestFiles();
    std::cout << "[PASS] Test 21: Automatic threshold and manual compaction\n";

    // 22. Fail maintenance after a Put has triggered and committed its own flush.
    {
        MiniLSM db(SyncMode::STANDARD);
        db.Open("test_wal.log");
        for (int i = 0; i < 3; ++i) {
            db.Put("key", "old");
            db.Flush();
        }
        for (int i = 0; i < 999; ++i) db.Put(std::to_string(i), "v");
        std::ofstream("sst_4.db.tmp") << "block compaction output";
        db.Put("key", "committed");
        assert(db.NeedsReopen() && db.Get("key", val) && val == "committed");
        assert(fs::file_size("test_wal.log") == 0);
        assert(Manifest::Load().levels[0].size() == 4);
        try {
            db.Delete("key");
            assert(false && "Further writes require recovery");
        } catch (const std::runtime_error&) {}
    }
    {
        MiniLSM db(SyncMode::STANDARD);
        db.Open("test_wal.log");
        assert(!db.NeedsReopen() && db.Get("key", val) && val == "committed");
        assert(!fs::exists("sst_4.db.tmp"));
        db.Put("next", "ok");
        db.Flush();
        assert(Manifest::Load().levels[0].empty());
    }
    {
        MiniLSM db;
        db.Open("test_wal.log");
        assert(db.Get("key", val) && val == "committed");
        assert(db.Get("next", val) && val == "ok");
    }
    CleanTestFiles();
    std::cout << "[PASS] Test 22: Failed maintenance preserves the successful mutation\n";

    std::cout << "All integrity tests passed!\n";
    return 0;
}
