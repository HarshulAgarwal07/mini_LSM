#include "minilsm/arena.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
constexpr std::size_t BATCH_SIZE = 1000;
constexpr int WARMUP = 20;
constexpr int BATCHES = 500;
using Sizes = std::array<std::size_t, BATCH_SIZE>;

struct Samples {
    std::vector<double> allocate_us;
    std::vector<double> release_us;
    std::size_t allocated = 0;
    std::size_t used = 0;
};

double Micros(Clock::duration elapsed) {
    return std::chrono::duration<double, std::micro>(elapsed).count();
}

// Both paths retain every pointer until verification. Keep clock reads
// outside the loop so they do not dominate a small bump allocation.
template <bool UseArena, bool Aligned>
void RunBatch(const Sizes& sizes, Arena& arena, Samples& samples, bool record) {
    std::array<char*, BATCH_SIZE> pointers;
    const auto start = Clock::now();
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        const auto size = sizes[i];
        char* p;
        if constexpr (!UseArena) {
            p = new char[size](); // Match the Arena's zero-initialized backing storage.
        } else if constexpr (Aligned) {
            p = arena.AllocateAligned(size, 8);
        } else {
            p = arena.Allocate(size);
        }
        pointers[i] = p;
        p[0] = static_cast<char>(i % 127);
        p[size - 1] = 'x';
    }
    const auto allocated = Clock::now();

    bool valid = true;
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        const char* p = pointers[i];
        valid &= p[0] == static_cast<char>(i % 127) && p[sizes[i] - 1] == 'x';
        if constexpr (Aligned) {
            valid &= reinterpret_cast<std::uintptr_t>(p) % 8 == 0;
        }
    }
    if constexpr (UseArena) {
        samples.allocated = arena.AllocatedBytes();
        samples.used = arena.UsedBytes();
    }

    const auto release = Clock::now();
    if constexpr (UseArena) {
        arena.Reset();
    } else {
        for (char* p : pointers) delete[] p;
    }
    const auto done = Clock::now();
    if (!valid) throw std::runtime_error("Payload or alignment check failed");
    if (record) {
        samples.allocate_us.push_back(Micros(allocated - start));
        samples.release_us.push_back(Micros(done - release));
    }
}

void Print(const char* name, Samples& samples) {
    const auto sum = [](const auto& values) {
        return std::accumulate(values.begin(), values.end(), 0.0);
    };
    const double count = BATCH_SIZE * samples.allocate_us.size();
    const double alloc = sum(samples.allocate_us);
    const double release = sum(samples.release_us);
    std::cout << name << " alloc M/s " << count / alloc
              << " combined M/s " << count / (alloc + release);
    for (auto* times : {&samples.allocate_us, &samples.release_us}) {
        std::sort(times->begin(), times->end());
        std::cout << (times == &samples.allocate_us ? " alloc" : " release")
                  << " us/batch p50 " << (*times)[times->size() / 2]
                  << " p99 " << (*times)[times->size() * 99 / 100];
    }
    std::cout << '\n';
}

template <bool Aligned = false>
void Compare(const char* name, const Sizes& sizes) {
    Arena storage;
    Samples heap, arena;
    for (int i = 0; i < WARMUP + BATCHES; ++i) {
        const bool record = i >= WARMUP;
        if (i % 2 == 0) RunBatch<false, Aligned>(sizes, storage, heap, record);
        RunBatch<true, Aligned>(sizes, storage, arena, record);
        if (i % 2 != 0) RunBatch<false, Aligned>(sizes, storage, heap, record);
    }
    const auto payload = std::accumulate(sizes.begin(), sizes.end(), std::size_t{0});
    if (arena.used < payload || arena.used > arena.allocated)
        throw std::runtime_error("Invalid Arena counters");
    std::cout << name << " payload " << payload << " used " << arena.used
              << " capacity " << arena.allocated
              << " utilization " << 100.0 * payload / arena.allocated << "%\n";
    Print("heap ", heap);
    Print("arena", arena);
}
} // namespace

int main() {
    std::cout << std::fixed << std::setprecision(3)
              << BATCHES << " batches of " << BATCH_SIZE << " after " << WARMUP << " warmups\n";
    Sizes sizes;
    sizes.fill(100);
    Compare("100 B", sizes);
    std::mt19937 rng(42);
    for (auto& size : sizes) size = 16 + rng() % 241;
    Compare<true>("16-256 B aligned to 8", sizes);
    sizes.fill(8192);
    Compare("8192 B", sizes);
}
