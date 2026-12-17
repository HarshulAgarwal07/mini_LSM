#include "minilsm/arena.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <random>
#include <vector>

namespace {
constexpr std::size_t BLOCK = 4096;

void CheckUsage(const Arena& arena, std::size_t allocated, std::size_t used) {
    assert(arena.AllocatedBytes() == allocated);
    assert(arena.UsedBytes() == used);
}

template <typename Request>
void ExpectInvalid(Request request) {
    try {
        request();
        assert(false && "Expected std::invalid_argument");
    } catch (const std::invalid_argument&) {
    }
}

void TestExactFit() {
    Arena arena;
    CheckUsage(arena, 0, 0);
    char* first = arena.Allocate(100);
    first[0] = 'a';
    assert(arena.Allocate(BLOCK - 100) == first + 100);
    CheckUsage(arena, BLOCK, BLOCK);
    arena.Allocate(BLOCK)[BLOCK - 1] = 'b';
    CheckUsage(arena, 2 * BLOCK, 2 * BLOCK);
    assert(first[0] == 'a');
}

void TestInvalidRequests() {
    Arena arena;
    ExpectInvalid([&] { arena.Allocate(0); });
    ExpectInvalid([&] { arena.AllocateAligned(0, 8); });
    CheckUsage(arena, 0, 0);
    char* first = arena.Allocate(3);
    ExpectInvalid([&] { arena.AllocateAligned(1, 0); });
    ExpectInvalid([&] { arena.AllocateAligned(1, 3); });
    ExpectInvalid([&] { arena.AllocateAligned(BLOCK + 1, 2 * alignof(std::max_align_t)); });
    CheckUsage(arena, BLOCK, 3);
    assert(arena.Allocate(1) == first + 3);
}

void TestAlignment() {
    Arena arena;
    char* first = arena.Allocate(3);
    assert(arena.AllocateAligned(8, 8) == first + 8);
    CheckUsage(arena, BLOCK, 16);
    arena.Allocate(BLOCK - 17);
    // One byte remains, but padding would consume it.
    char* next = arena.AllocateAligned(1, 8);
    assert(reinterpret_cast<std::uintptr_t>(next) % 8 == 0);
    CheckUsage(arena, 2 * BLOCK, BLOCK);
    for (std::size_t alignment = 1; alignment <= alignof(std::max_align_t); alignment *= 2) {
        char* full = arena.AllocateAligned(BLOCK, alignment);
        assert(reinterpret_cast<std::uintptr_t>(full) % alignment == 0);
        full[BLOCK - 1] = 'x';
    }
}

void TestLargeBlocks() {
    for (bool aligned : {false, true}) {
        Arena arena;
        auto allocate = [&](std::size_t bytes) {
            return aligned ? arena.AllocateAligned(bytes, alignof(std::max_align_t))
                           : arena.Allocate(bytes);
        };
        char* first = allocate(BLOCK + 1);
        first[BLOCK] = 'x';
        CheckUsage(arena, BLOCK + 1, BLOCK + 1);
        char* small = arena.Allocate(100);
        char* large = allocate(10000);
        if (aligned) {
            assert(reinterpret_cast<std::uintptr_t>(large) % alignof(std::max_align_t) == 0);
        }
        large[9999] = 'y';
        assert(arena.Allocate(200) == small + 100);
        CheckUsage(arena, 2 * BLOCK + 10001, BLOCK + 10301);
        assert(first[BLOCK] == 'x' && large[9999] == 'y');
    }
}

void TestReset() {
    Arena arena;
    for (int i = 0; i < 3; ++i) {
        arena.AllocateAligned(8, 8)[0] = 'a';
        arena.Allocate(10000)[9999] = 'b';
        CheckUsage(arena, BLOCK + 10000, 10008);
        arena.Reset();
        arena.Reset();
        CheckUsage(arena, 0, 0);
    }
}

void TestPointerStability() {
    struct Slice {
        char* data;
        std::size_t size;
        char marker;
    };
    Arena arena;
    std::mt19937 rng(42);
    std::vector<Slice> slices;
    for (int i = 0; i < 2000; ++i) {
        const std::size_t size = 1 + rng() % 5000;
        const std::size_t alignment = 1u << (rng() % 4);
        char* data = arena.AllocateAligned(size, alignment);
        assert(reinterpret_cast<std::uintptr_t>(data) % alignment == 0);
        const char marker = static_cast<char>(1 + i % 127);
        std::fill_n(data, size, marker);
        slices.push_back({data, size, marker});
        assert(arena.UsedBytes() <= arena.AllocatedBytes());
    }
    for (const auto& slice : slices) {
        assert(std::all_of(slice.data, slice.data + slice.size,
                           [&](char byte) { return byte == slice.marker; }));
    }
}
} // namespace

int main() {
    TestExactFit();
    std::cout << "[PASS] 1. Lazy allocation, exact fit and rollover\n";
    TestInvalidRequests();
    std::cout << "[PASS] 2. Invalid requests preserve active block and counters\n";
    TestAlignment();
    std::cout << "[PASS] 3. Alignment, padding and unused block tails\n";
    TestLargeBlocks();
    std::cout << "[PASS] 4. Dedicated blocks preserve normal allocation state\n";
    TestReset();
    std::cout << "[PASS] 5. Repeated reset and reuse\n";
    TestPointerStability();
    std::cout << "[PASS] 6. Seeded payload checks across block growth\n";
}
