#include "minilsm/mini_lsm.h"

#include <cassert>
#include <filesystem>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>
#include <unistd.h>

namespace {
using Rows = std::vector<std::pair<std::string, std::string>>;
using Oracle = std::map<std::string, std::string>;

void Check(MiniLSM& db, const Oracle& oracle, const std::string& lo, const std::string& hi) {
    Rows expected;
    for (auto it = oracle.lower_bound(lo); it != oracle.end() && it->first < hi; ++it) {
        expected.emplace_back(*it);
    }
    const auto before = db.CacheStats();
    const auto actual = db.Scan(lo, hi);
    assert(actual == expected);
    const auto after = db.CacheStats();
    assert(before.hits == after.hits && before.misses == after.misses &&
           before.evictions == after.evictions && before.bytes == after.bytes);
}

void TestScans() {
    Oracle oracle;
    const std::string high(2, static_cast<char>(255));
    const std::string binary("a\0b", 3);
    Rows saved;
    {
        MiniLSM db;
        db.Open("scan.log");
        Check(db, oracle, "", high);
        auto put = [&](const std::string& key, const std::string& value) {
            db.Put(key, value);
            oracle[key] = value;
        };
        put("", "");
        put("a", "old");
        put(binary, std::string("v\0x", 3));
        put("b", std::string(8192, 'b'));
        put("c", "removed");
        Check(db, oracle, "", high);
        db.Flush();
        db.Delete("a");
        oracle.erase("a");
        put("b", "new");
        db.Flush();
        std::string value;
        assert(db.Get("b", value) && value == "new");
        assert(db.CacheStats().bytes > 0);
        Check(db, oracle, "a", "c");
        put("a", "restored");
        db.Delete("c");
        oracle.erase("c");
        Check(db, oracle, "", high);
        Check(db, oracle, binary, "b");
        Check(db, oracle, "a", "a");
        Check(db, oracle, "z", "a");
        Check(db, oracle, "c", high);
        saved = db.Scan("", high);
    }
    assert(saved == Rows(oracle.begin(), oracle.end()));
    std::cout << "[PASS] 1. Half-open bounds, binary data, version resolution and owned output\n";

    std::mt19937 rng(42);
    std::vector<std::string> keys{"", "a", binary, "b", "c", std::string(1, static_cast<char>(255))};
    for (int i = 0; i < 120; ++i) keys.push_back(std::to_string(i));
    auto key = [&]() { return keys[rng() % keys.size()]; };
    for (int epoch = 0; epoch < 4; ++epoch) {
        MiniLSM db(SyncMode::NONE, epoch % 2 ? 65536 : 0);
        db.Open("scan.log");
        auto suite = [&]() {
            Check(db, oracle, "", high);
            Check(db, oracle, "a", "a");
            Check(db, oracle, "z", "a");
            Check(db, oracle, "", "a");
            Check(db, oracle, "a", "z");
            for (int i = 0; i < 10; ++i) {
                const auto lo = key();
                Check(db, oracle, lo, key());
            }
        };
        suite();
        for (int n = 1; n <= 500; ++n) {
            const auto k = key();
            if (rng() % 3 == 0) {
                db.Delete(k);
                oracle.erase(k);
            } else {
                const auto size = rng() % 9 == 0 ? 0 : (n % 97 == 0 ? 8192 : 100);
                const std::string value(size, static_cast<char>(rng()));
                db.Put(k, value);
                oracle[k] = value;
            }
            if (n % 50 == 0) suite();
            if (n % 150 == 0) {
                db.Flush();
                suite();
            }
        }
    }
    std::cout << "[PASS] 2. 840 differential scans across 2000 mutations, flushes and reopens\n";
}
} // namespace

int main() {
    namespace fs = std::filesystem;
    const auto original = fs::current_path();
    const auto dir = original / ("scan-" + std::to_string(getpid()));
    if (!fs::create_directory(dir)) throw std::runtime_error("Test directory exists");
    fs::current_path(dir);
    TestScans();
    fs::current_path(original);
    fs::remove_all(dir);
}
