#include <algorithm>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <random>
#include <string>
#include <vector>
#include "minilsm/mini_lsm.h"

using Clock = std::chrono::steady_clock;

void PrintStats(const std::string& name, std::vector<double>& latencies_us, double total_sec) {
    std::sort(latencies_us.begin(), latencies_us.end());
    size_t n = latencies_us.size();
    double ops_sec = n / total_sec;
    double p50 = latencies_us[n * 50 / 100];
    double p99 = latencies_us[n * 99 / 100];

    std::cout << std::left << std::setw(14) << name
              << " | " << std::setw(10) << std::fixed << std::setprecision(0) << ops_sec << " ops/s"
              << " | p50: " << std::setw(7) << std::setprecision(1) << p50 << " us"
              << " | p99: " << std::setw(7) << p99 << " us\n";
}

int main(int argc, char** argv) {
    const std::string mode = argc == 1 ? "NONE" : argv[1];
    if (argc > 2 || (mode != "NONE" && mode != "STANDARD" && mode != "FULL")) {
        std::cerr << "Usage: bench [NONE|STANDARD|FULL]\n";
        return 2;
    }
    if (!std::filesystem::is_empty(".")) {
        std::cerr << "Run bench in a fresh empty directory.\n";
        return 2;
    }
    std::cout << "Sync mode " << mode << '\n';
    constexpr int N = 10000;
    std::vector<std::string> keys(N);
    std::string value(100, 'x'); // 100-byte payload

    std::mt19937 rng(42);
    for (int i = 0; i < N; ++i) {
        keys[i] = "key_" + std::to_string(rng());
    }

    MiniLSM db(mode == "FULL" ? SyncMode::FULL :
               mode == "STANDARD" ? SyncMode::STANDARD : SyncMode::NONE);
    db.Open("bench_wal.log");

    // 1. fillrandom
    std::vector<double> lat(N);
    auto t_start = Clock::now();
    for (int i = 0; i < N; ++i) {
        auto t0 = Clock::now();
        db.Put(keys[i], value);
        lat[i] = std::chrono::duration<double, std::micro>(Clock::now() - t0).count();
    }
    double elapsed = std::chrono::duration<double>(Clock::now() - t_start).count();
    PrintStats("fillrandom", lat, elapsed);

    // 2. readrandom (existing keys)
    std::string out;
    t_start = Clock::now();
    for (int i = 0; i < N; ++i) {
        auto t0 = Clock::now();
        const bool found = db.Get(keys[rng() % N], out);
        lat[i] = std::chrono::duration<double, std::micro>(Clock::now() - t0).count();
        if (!found || out != value) throw std::runtime_error("readrandom verification failed");
    }
    elapsed = std::chrono::duration<double>(Clock::now() - t_start).count();
    PrintStats("readrandom", lat, elapsed);

    // 3. readmissing (keys not in DB)
    t_start = Clock::now();
    for (int i = 0; i < N; ++i) {
        auto t0 = Clock::now();
        const bool found = db.Get("missing_" + std::to_string(i), out);
        lat[i] = std::chrono::duration<double, std::micro>(Clock::now() - t0).count();
        if (found) throw std::runtime_error("readmissing verification failed");
    }
    elapsed = std::chrono::duration<double>(Clock::now() - t_start).count();
    PrintStats("readmissing", lat, elapsed);
    // 4. Append a non-digit to a stored key below the maximum. Every probe
    // sorts strictly between two stored keys and cannot match a generated key.
    const auto [smallest, largest] = std::minmax_element(keys.begin(), keys.end());
    std::vector<std::string> probes;
    probes.reserve(N);
    for (const auto& key : keys) {
        probes.push_back((key == *largest ? *smallest : key) + "/");
    }
    t_start = Clock::now();
    for (int i = 0; i < N; ++i) {
        auto t0 = Clock::now();
        const bool found = db.Get(probes[i], out);
        lat[i] = std::chrono::duration<double, std::micro>(Clock::now() - t0).count();
        if (found) throw std::runtime_error("readinrange verification failed");
    }
    elapsed = std::chrono::duration<double>(Clock::now() - t_start).count();
    PrintStats("readinrange", lat, elapsed);
    return 0;
}
