#include "minilsm/mini_lsm.h"

#include <cassert>
#include <filesystem>
#include <iostream>
#include <unistd.h>

namespace {
DataBlockReader MakeBlock(std::size_t bytes) {
    DataBlockBuilder builder;
    builder.Add(EncodeRecord(1, 1, "k", std::string(bytes - 26, 'x')));
    return DataBlockReader(builder.Finish());
}

void TestLRU() {
    BlockCache cache(100);
    const BlockCache::Key a{1, 0}, b{1, 40}, c{2, 0};
    cache.Insert(a, MakeBlock(40));
    cache.Insert(b, MakeBlock(60));
    assert(cache.GetStats().bytes == 100);
    assert(cache.Find(a));
    cache.Insert(c, MakeBlock(50));
    assert(!cache.Find(b) && cache.Find(a) && cache.Find(c));
    cache.Insert(a, MakeBlock(40));
    assert(cache.GetStats().bytes == 90);
    cache.Insert(b, MakeBlock(101));
    assert(cache.GetStats().evictions == 1 && !cache.Find(b));
    cache.Insert(b, MakeBlock(100));
    assert(cache.GetStats().evictions == 3 && cache.GetStats().bytes == 100);
    assert(!cache.Find(a) && !cache.Find(c) && cache.Find(b));
}

void TestDatabase() {
    const auto original = std::filesystem::current_path();
    const auto dir = original / ("cache-" + std::to_string(getpid()));
    if (!std::filesystem::create_directory(dir)) throw std::runtime_error("Test directory exists");
    std::filesystem::current_path(dir);
    const std::string wal = "cache.log";
    std::string out;
    {
        MiniLSM db(SyncMode::NONE, 256);
        db.Open(wal);
        db.Put("a", "old");
        db.Put("b", "stable");
        db.Flush();
        assert(db.Get("a", out) && out == "old");
        assert(db.Get("b", out) && out == "stable");
        assert(db.CacheStats().misses == 1 && db.CacheStats().hits == 1);
        db.Delete("a");
        db.Put("c", "new");
        db.Flush();
        assert(!db.Get("a", out));
        assert(db.Get("c", out) && out == "new");
        assert(db.Get("b", out) && out == "stable");
        // A Bloom false positive for "b" in the newer file can add a hit.
        assert(db.CacheStats().misses == 2 && db.CacheStats().hits >= 3);
        db.Put("z", std::string(5000, 'z'));
        db.Flush();
        assert(db.Get("z", out) && out.size() == 5000);
        assert(db.CacheStats().evictions == 0 && db.CacheStats().misses == 2);
    }
    {
        MiniLSM db(SyncMode::NONE, 0);
        db.Open(wal);
        assert(db.Get("b", out) && out == "stable");
        assert(!db.Get("a", out));
        assert(db.CacheStats().bytes == 0 && db.CacheStats().misses == 0);
    }
    {
        MiniLSM db;
        db.Open(wal);
        assert(!db.Get("a", out) && !db.Get("a", out));
        assert(db.CacheStats().misses == 1 && db.CacheStats().hits == 1);
    }
    std::filesystem::copy_file("sst_1.db", "sst_01.db");
    try {
        MiniLSM duplicate;
        duplicate.Open(wal);
        assert(false && "Ambiguous cache identity accepted");
    } catch (const std::runtime_error& e) {
        assert(std::string(e.what()) == "Duplicate SSTable ID");
    }
    std::filesystem::remove("sst_01.db");
    std::filesystem::remove(wal);
    std::filesystem::remove("MANIFEST");
    for (int i = 0; i < 3; ++i) std::filesystem::remove("sst_" + std::to_string(i) + ".db");
    std::filesystem::current_path(original);
    std::filesystem::remove(dir);
}
} // namespace

int main() {
    TestLRU();
    std::cout << "[PASS] 1. LRU promotion, exact fit, duplicate and multiple evictions\n";
    TestDatabase();
    std::cout << "[PASS] 2. Shared cache, tombstones, oversized bypass, disable and reopen\n";
}
