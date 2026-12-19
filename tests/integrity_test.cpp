#include "minilsm/mini_lsm.h"
#include<iostream>
#include<cassert>
#include<fstream>
#include<filesystem>

//TESTS
namespace fs = std::filesystem;

void CleanTestFiles() {
    fs::remove("test_wal.log");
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

    // Numeric ordering, sparse IDs above INT64_MAX, and exact temp cleanup.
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
    std::ofstream("sst_10000000000000000001.db.tmp") << "partial";
    std::ofstream("sst_12x.db.tmp") << "unrelated";
    {
        MiniLSM db(SyncMode::FULL);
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

    std::cout << "All integrity tests passed!\n";
    return 0;
}
