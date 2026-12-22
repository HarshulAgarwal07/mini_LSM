#include "minilsm/mini_lsm.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
constexpr int TABLE_SIZE = 1000;

struct Row {
    std::string key;
    std::string value;
    bool deleted = false;
};

void Measure(MiniLSM& db, const std::vector<Row>& rows, int width, int scans) {
    const int count = static_cast<int>(rows.size()) - 1;
    std::mt19937 rng(42);
    std::vector<double> micros;
    micros.reserve(scans);
    std::size_t returned = 0;
    for (int n = -10; n < scans; ++n) {
        const int first = rng() % (count - width + 1);
        const int end = first + width;
        const auto start = Clock::now();
        const auto result = db.Scan(rows[first].key, rows[end].key);
        const auto elapsed = Clock::now() - start;

        std::size_t pos = 0;
        for (int i = first; i < end; ++i) {
            if (rows[i].deleted) continue;
            if (pos >= result.size() || result[pos].first != rows[i].key ||
                result[pos].second != rows[i].value) {
                throw std::runtime_error("Wrong scan row");
            }
            ++pos;
        }
        if (pos != result.size()) throw std::runtime_error("Extra scan rows");
        if (n >= 0) {
            returned += pos;
            micros.push_back(std::chrono::duration<double, std::micro>(elapsed).count());
        }
    }
    const double seconds = std::accumulate(micros.begin(), micros.end(), 0.0) / 1e6;
    std::sort(micros.begin(), micros.end());
    std::cout << width << ',' << scans << ',' << returned << ',' << scans / seconds
              << ',' << returned / seconds << ',' << micros[scans / 2]
              << ',' << micros[scans * 99 / 100] << '\n';
}
} // namespace

int main(int argc, char** argv) {
    const std::string mode = argc >= 2 ? argv[1] : "";
    const std::string policy = argc == 3 ? argv[2] : "manual";
    if (argc > 3 || (mode != "distinct" && mode != "single" && mode != "overlap") ||
        (policy != "manual" && policy != "auto" && policy != "drain")) {
        std::cerr << "Usage: scan_bench distinct|single|overlap [manual|auto|drain]\n";
        return 2;
    }
    if (!std::filesystem::is_empty(".")) {
        std::cerr << "Run scan_bench in a fresh empty directory.\n";
        return 2;
    }

    // Preserve the M4 benchmark's one- and ten-table layouts.
    MiniLSM db(SyncMode::NONE, BlockCache::DEFAULT_CAPACITY,
               policy == "manual" ? CompactionMode::MANUAL : CompactionMode::AUTOMATIC);
    db.Open("scan.log");
    const int count = mode == "distinct" ? 10 * TABLE_SIZE : TABLE_SIZE;
    // One extra key gives the exclusive upper bound for a full scan.
    std::vector<Row> rows(count + 1);
    std::vector<int> order(count);
    std::iota(order.begin(), order.end(), 0);
    for (int i = 0; i <= count; ++i) rows[i].key = "key_" + std::to_string(100000 + i);
    std::mt19937 rng(42);
    // Single and overlap have identical latest values and tombstones.
    for (int generation = mode == "overlap" ? 0 : 9; generation <= 9; ++generation) {
        std::shuffle(order.begin(), order.end(), rng);
        for (int i : order) {
            auto& row = rows[i];
            row.deleted = mode != "distinct" && (i + generation) % 5 == 0;
            if (row.deleted) {
                db.Delete(row.key);
            } else {
                row.value = std::string(100, 'a' + generation);
                row.value.replace(0, row.key.size(), row.key);
                db.Put(row.key, row.value);
            }
        }
    }
    if (db.NeedsReopen()) throw std::runtime_error("Maintenance failed");
    if (policy == "drain") db.CompactLevel(0);
    const auto manifest = Manifest::Load();
    std::size_t tables = 0;
    for (const auto& level : manifest.levels) tables += level.size();
    if (std::filesystem::file_size("scan.log") != 0 ||
        (policy == "manual" && tables != (mode == "single" ? 1U : 10U)) ||
        std::distance(std::filesystem::directory_iterator("."), std::filesystem::directory_iterator{}) !=
            static_cast<std::ptrdiff_t>(tables + 2))
        throw std::runtime_error("Unexpected flush layout");

    std::cout << std::fixed << std::setprecision(3)
              << "width,scans,rows,scans_per_s,rows_per_s,p50_us,p99_us\n";
    for (int width : {1, 10, 100, 1000, 10000}) {
        if (width <= count) Measure(db, rows, width, width <= 100 ? 2000 : 300);
    }
    const auto stats = db.CacheStats();
    if (stats.hits || stats.misses || stats.evictions || stats.bytes)
        throw std::runtime_error("Scan used the point cache");
}
