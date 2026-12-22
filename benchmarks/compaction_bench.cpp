#include "minilsm/mini_lsm.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <sys/resource.h>
#include <vector>

// GNU ld wrappers apply only to this executable. Count successful user-space
// writes (including WAL, tables and metadata), not device or journal traffic.
static uint64_t written, publications;
extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" ssize_t __wrap_write(int fd, const void* p, size_t n) {
    const auto result = __real_write(fd, p, n);
    if (result > 0 && fd > 2) written += result;
    return result;
}
extern "C" int __real_rename(const char*, const char*);
extern "C" int __wrap_rename(const char* from, const char* to) {
    const int result = __real_rename(from, to);
    if (!result && std::string_view(to) == "MANIFEST") ++publications;
    return result;
}

namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Samples {
    std::vector<double> us;
    void Add(Clock::time_point start) {
        const auto elapsed = Clock::now() - start;
        us.push_back(std::chrono::duration<double, std::micro>(elapsed).count());
    }
    void Report(const std::string& name) {
        std::sort(us.begin(), us.end());
        const double total = std::accumulate(us.begin(), us.end(), 0.);
        auto q = [&](std::size_t percent) {
            return us.empty() ? 0. : us[(us.size() * percent + 99) / 100 - 1];
        };
        std::cout << name << "_n=" << us.size() << ' ' << name << "_ops="
                  << (total ? us.size() * 1e6 / total : 0.) << ' ' << name << "_p50=" << q(50)
                  << ' ' << name << "_p99=" << q(99) << ' ' << name << "_max=" << q(100)
                  << ' ' << name << "_us=" << total << ' ';
    }
};

std::string Key(int i) {
    return "k" + std::to_string(100000000 + i);
}
std::string Value(int i, int generation, int size) {
    std::string value(size, 'a' + generation % 26);
    const auto prefix = std::to_string(generation) + "-" + Key(i);
    value.replace(0, prefix.size(), prefix);
    return value;
}
}

int main(int argc, char** argv) {
    Check(argc == 8, "usage: compaction_bench seq|random|churn|hot keys value_bytes generations manual|auto NONE|STANDARD|FULL seed");
    Check(fs::is_empty("."), "Run in a fresh empty directory");
    const std::string mode = argv[1], policy = argv[5], sync = argv[6];
    const int n = std::stoi(argv[2]), size = std::stoi(argv[3]), generations = std::stoi(argv[4]);
    const auto seed = std::stoul(argv[7]);
    Check(n >= 1000 && n <= 100000000 && n % 1000 == 0 && size >= 32 && size <= 65536 &&
          generations > 0 && generations <= 1000, "invalid workload size");
    Check(mode == "seq" || mode == "random" || mode == "churn" || mode == "hot", "invalid workload");
    Check(policy == "manual" || policy == "auto", "invalid policy");
    Check(sync == "NONE" || sync == "STANDARD" || sync == "FULL", "invalid sync mode");
    const auto durability = sync == "FULL" ? SyncMode::FULL :
                            sync == "STANDARD" ? SyncMode::STANDARD : SyncMode::NONE;
    const auto scheduling = policy == "auto" ? CompactionMode::AUTOMATIC : CompactionMode::MANUAL;
    std::vector<int> version(n, -1), order(n);
    std::iota(order.begin(), order.end(), 0);
    std::mt19937 rng(seed);
    Samples writes, flush, maintenance, opens, hits, misses, scans;
    uint64_t input = 0, deletes = 0, wal = 0, bytes = 0;
    {
        MiniLSM db(durability, BlockCache::DEFAULT_CAPACITY, scheduling);
        db.Open("wal");
        Check(publications == 1 && written == fs::file_size("MANIFEST"), "I/O wrappers inactive");
        written = publications = 0;
        for (int g = 0; g < generations; ++g) {
            if (mode == "hot" && g == 1) {
                order.resize(1000);
                std::iota(order.begin(), order.end(), n / 2);
            }
            if (mode != "seq") std::shuffle(order.begin(), order.end(), rng);
            for (int i : order) {
                const auto key = Key(i);
                const bool del = mode == "churn" && (i + g) % 5 == 0;
                const auto value = del ? std::string{} : Value(i, g, size);
                const auto before = publications;
                const auto start = Clock::now();
                if (del) db.Delete(key);
                else db.Put(key, value);
                writes.Add(start);
                Check(!db.NeedsReopen(), "failed compaction");
                if (publications > before) {
                    Check(publications - before <= 2, "more than one compaction in a flush");
                    (publications - before == 2 ? maintenance : flush).us.push_back(writes.us.back());
                }
                version[i] = del ? -1 : g;
                input += key.size() + value.size();
                deletes += del;
            }
        }
        bytes = written;
        wal = input + writes.us.size() * RECORD_HEADER_SIZE;
        Check(bytes > wal && fs::file_size("wal") == 0, "incomplete flush");
        Check((flush.us.size() + maintenance.us.size()) * 1000 == writes.us.size(), "wrong flush count");
    }

    std::vector<int> live;
    for (int i = 0; i < n; ++i) if (version[i] >= 0) live.push_back(i);
    const uint64_t live_bytes = live.size() * (Key(0).size() + size);
    uint64_t rows = 0, read_blocks = 0, miss_blocks = 0, cache_hits = 0;
    auto scan = [&](MiniLSM& db, int first, int limit, bool timed) {
        const auto lo = Key(first), hi = Key(limit);
        const auto start = Clock::now();
        const auto result = db.Scan(lo, hi);
        if (timed) scans.Add(start);
        std::size_t pos = 0;
        for (int i = first; i < limit; ++i) {
            if (version[i] < 0) continue;
            Check(pos < result.size() && result[pos].first == Key(i) &&
                  result[pos].second == Value(i, version[i], size), "wrong scan");
            ++pos;
        }
        Check(pos == result.size(), "extra rows");
        if (timed) rows += pos;
    };
    {
        MiniLSM db(durability, BlockCache::DEFAULT_CAPACITY, scheduling);
        auto start = Clock::now();
        db.Open("wal");
        opens.Add(start);
        rng.seed(seed + 1);
        std::string value;
        for (int j = 0; j < 10000; ++j) {
            const int i = live[rng() % live.size()];
            const auto key = Key(i);
            start = Clock::now();
            const bool found = db.Get(key, value);
            hits.Add(start);
            Check(found && value == Value(i, version[i], size), "wrong hit");
        }
        read_blocks = db.CacheStats().misses;
        cache_hits = db.CacheStats().hits;
        for (int j = 0; j < 10000; ++j) {
            const auto key = Key(rng() % (n - 1)) + "!";
            start = Clock::now();
            const bool found = db.Get(key, value);
            misses.Add(start);
            Check(!found, "false hit");
        }
        miss_blocks = db.CacheStats().misses - read_blocks;
        for (int j = 0; j < 100; ++j) {
            const int first = rng() % (n - 999);
            scan(db, first, first + 1000, true);
        }
        // Verify the complete visible state after reopening, outside all timers.
        for (int first = 0; first < n; first += 4096)
            scan(db, first, std::min(first + 4096, n), false);
        for (int i = 0; i < n; ++i)
            if (version[i] < 0) Check(!db.Get(Key(i), value), "resurrected deletion");
    }

    const auto manifest = Manifest::Load();
    uint64_t tables = 0, stored = fs::file_size("MANIFEST"), records = 0, tombstones = 0;
    std::string layout;
    for (const auto& level : manifest.levels) {
        layout += (layout.empty() ? "" : "/") + std::to_string(level.size());
        for (const auto& meta : level) {
            ++tables;
            stored += meta.table_size;
            SSTableReader reader("sst_" + std::to_string(meta.sstable_id) + ".db");
            SSTableIterator it(reader);
            for (it.Seek(""); it.Valid(); it.Next()) {
                ++records;
                tombstones += it.IsDeleted();
            }
        }
    }
    Check(static_cast<uint64_t>(std::distance(fs::directory_iterator("."), fs::directory_iterator{}))
          == tables + 2, "leftover files");
    struct rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    std::cout << std::fixed << std::setprecision(6)
              << "target_mib=" << CompactionOutputWriter::TARGET_SSTABLE_SIZE / 1048576
              << " keys=" << n << " value=" << size << " generations=" << generations
              << " mode=" << mode << " policy=" << policy << " sync=" << sync << " seed=" << seed
              << " input=" << input << " written=" << bytes << " wal=" << wal
              << " live=" << live_bytes << " stored=" << stored << " layout=" << layout
              << " records=" << records << " tombstones=" << tombstones << " deletes=" << deletes
              << " write_amp=" << double(bytes) / input << " space_amp=" << double(stored) / live_bytes
              << " hit_blocks=" << double(read_blocks) / hits.us.size()
              << " miss_blocks=" << double(miss_blocks) / misses.us.size()
              << " hit_cache=" << cache_hits << " scan_rows=" << rows << " peak_kib=" << usage.ru_maxrss << ' ';
    writes.Report("write");
    flush.Report("flush");
    maintenance.Report("compact");
    opens.Report("open");
    hits.Report("hit");
    misses.Report("miss");
    scans.Report("scan");
    std::cout << '\n';
}
