#include "minilsm/data_block.h"

#include <cassert>
#include <iostream>
#include <string_view>

template <typename Action>
void ExpectError(Action action) {
    try {
        action();
        assert(false && "Expected a block or record error");
    } catch (const std::runtime_error&) {
    }
}

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::string_view test = argv[1];
    DataBlockBuilder builder;
    const std::string binary("a\0b", 3);
    builder.Add(EncodeRecord(1, 1, "apple", binary));
    builder.Add(EncodeRecord(0, 2, "banana", ""));
    builder.Add(EncodeRecord(1, 3, "cherry", ""));
    const DataBlockReader reader(builder.Finish());
    std::string value = "old";

    if (test == "hit") {
        assert(reader.Get("apple", value) == LookupResult::FOUND);
        assert(value == binary);
        assert(reader.Get("cherry", value) == LookupResult::FOUND);
        assert(value.empty());
        assert(reader.Get("apple", value) == LookupResult::FOUND && value == binary);
        std::cout << "[PASS] 1. Repeated lookups, binary and empty values\n";
    } else if (test == "miss") {
        assert(reader.Get("zebra", value) == LookupResult::NOT_FOUND);
        std::cout << "[PASS] 2. Lookup past the final key\n";
    } else {
        assert(test == "bounds");
        assert(reader.Get("banana", value) == LookupResult::DELETED);
        assert(reader.Get("ab", value) == LookupResult::NOT_FOUND);
        assert(reader.Get("berry", value) == LookupResult::NOT_FOUND);
        std::cout << "[PASS] 3. Tombstone and early misses\n";

        auto block = builder.Finish();
        assert(block == builder.Finish());
        block[21] ^= 1;
        ExpectError([&] { DataBlockReader bad(block); });
        block = builder.Finish();
        block.back() ^= 1;
        ExpectError([&] { DataBlockReader bad(block); });
        ExpectError([] { DataBlockReader bad(std::string(24, 'x')); });
        std::cout << "[PASS] 4. Truncation, payload and checksum corruption\n";

        builder.Reset();
        auto record = EncodeRecord(1, 1, "apple", binary);
        record.back() ^= 1;
        builder.Add(record); // Valid block checksum around a corrupt record.
        const DataBlockReader corrupt(builder.Finish());
        ExpectError([&] { corrupt.Get("apple", value); });
        std::cout << "[PASS] 5. Record checksum failure propagates\n";

        builder.Reset();
        ExpectError([&] { builder.Finish(); });
        ExpectError([&] { builder.Add(""); });
        builder.Add(EncodeRecord(1, 1, "k", std::string(4096 - 22, 'x')));
        assert(builder.Size() == 4096 && !builder.CanFit(1));
        ExpectError([&] { builder.Add(record); });
        builder.Reset();
        builder.Add(EncodeRecord(1, 1, "k", std::string(5000, 'x')));
        assert(!builder.CanFit(1) && !builder.CanFit(5000));
        assert(builder.Finish().size() == 5026);
        std::cout << "[PASS] 6. Reset, exact fit and oversized record isolation\n";
    }
}
