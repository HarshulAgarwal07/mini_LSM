#include "minilsm/ss_table.h"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <unistd.h>

namespace {
template <typename Action>
void ExpectError(Action action) {
    try {
        action();
        assert(false && "Expected invalid metadata to be rejected");
    } catch (const std::runtime_error&) {
    } catch (const std::invalid_argument&) {
    }
}

// Recompute the checksum to exercise format checks independently of corruption.
void RefreshChecksum(std::string& bytes) {
    const auto n = bytes.size() - sizeof(uint32_t);
    const auto crc = crc32c::Crc32c(bytes.data(), n);
    std::memcpy(bytes.data() + n, &crc, sizeof(crc));
}

void TestIndex() {
    SparseIndex index;
    assert(SparseIndex::Decode(index.Encode()).Empty());
    assert(index.BeyondLastKey(""));
    const std::string key("a\0b", 3);
    index.Add(key, 0, 42);
    index.Add("z", 42, 100);
    ExpectError([&] { index.Add("z", 142, 100); });
    ExpectError([&] { index.Add("b", 142, 100); });
    ExpectError([&] { index.Add("zz", 142, 0); });
    auto bytes = index.Encode();
    const auto restored = SparseIndex::Decode(bytes);
    assert(restored.Size() == 2 && restored.Encode() == bytes);
    assert(restored.Find(key).value().offset == 0);
    assert(restored.Find("b").value().offset == 42);
    assert(!restored.Find("zz"));
    assert(!restored.BeyondLastKey("b"));
    assert(!restored.BeyondLastKey("z"));
    assert(restored.BeyondLastKey(std::string_view("z\0", 2)));
    bytes[4] ^= 1;
    ExpectError([&] { SparseIndex::Decode(bytes); });
    bytes.replace(4, 4, 4, '\xff');
    RefreshChecksum(bytes);
    ExpectError([&] { SparseIndex::Decode(bytes); });
}

void TestLayout() {
    const uint64_t offset = uint64_t{1} << 34;
    for (uint64_t filter_size : {0, 128}) {
        Footer footer;
        footer.index_handle = {offset, 100};
        if (filter_size) footer.filter_handle = {offset - filter_size, filter_size};
        footer.max_seq = UINT64_MAX - 1;
        const auto bytes = footer.Encode();
        assert(bytes.size() == 56);
        const auto decoded = Footer::Decode(bytes, offset + 100 + 56);
        assert(decoded.index_handle.offset == offset && decoded.index_handle.size == 100);
        assert(decoded.filter_handle.offset == footer.filter_handle.offset);
        assert(decoded.filter_handle.size == filter_size);
        assert(decoded.max_seq == footer.max_seq);
    }
}

void TestCorruption() {
    const auto bytes = Footer{{100, 20}, {}, 7}.Encode();
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        ExpectError([&] { Footer::Decode(bytes.substr(0, i), 176); });
        auto bad = bytes;
        bad[i] ^= 1;
        ExpectError([&] { Footer::Decode(bad, 176); });
    }
    ExpectError([&] { Footer::Decode(bytes + "x", 176); });
    ExpectError([&] { Footer::Decode(bytes, 55); });
    for (int pos : {0, 8}) {
        auto bad = bytes;
        bad[pos] ^= 1;
        RefreshChecksum(bad);
        ExpectError([&] { Footer::Decode(bad, 176); });
    }
}

void TestBounds() {
    auto reject = [](BlockHandle index, BlockHandle filter) {
        const auto bytes = Footer{index, filter, 7}.Encode();
        ExpectError([&] { Footer::Decode(bytes, 176); });
    };
    reject({113, 7}, {});
    reject({100, 19}, {});
    reject({100, 21}, {});
    reject({UINT64_MAX, 121}, {});
    reject({100, 20}, {1, 0});
    reject({100, 20}, {90, 9});
    reject({100, 20}, {90, 11});
    reject({100, 20}, {UINT64_MAX, 101});
}

void TestBuilder() {
    const auto path = std::filesystem::temp_directory_path() /
                      ("minilsm-builder-" + std::to_string(getpid()) + ".db");
    WritableFile file;
    file.OpenExclusive(path.string());
    SSTableBuilder builder(file, 4);
    try {
        builder.Finish();
        assert(false && "Empty table accepted");
    } catch (const std::logic_error&) {}

    builder.Add("", "first", 3, false);
    ExpectError([&] { builder.Add("", "duplicate", 100, false); });
    builder.Add("a", "ignored", 42, true);
    ExpectError([&] { builder.Add("", "out of order", 99, false); });
    const std::string large(5000, 'x');
    builder.Add("b", large, 1, false);
    ExpectError([&] { builder.Add("b", "duplicate", 98, false); });
    builder.Add("c", "last", 2, false);
    builder.Finish();
    try {
        builder.Finish();
        assert(false && "Repeated Finish accepted");
    } catch (const std::logic_error&) {}
    try {
        builder.Add("d", "", 4, true);
        assert(false && "Add after Finish accepted");
    } catch (const std::logic_error&) {}
    file.Close();

    {
        SSTableReader table(path.string());
        std::string result;
        assert(table.MaxSeq() == 42);
        assert(table.Get("c", result) == LookupResult::FOUND && result == "last");
        assert(table.Get("a", result) == LookupResult::DELETED);
        assert(table.Get("b", result) == LookupResult::FOUND && result == large);
        assert(table.Get("ab", result) == LookupResult::NOT_FOUND);
        assert(table.Get("z", result) == LookupResult::NOT_FOUND);
        assert(table.Get("", result) == LookupResult::FOUND && result == "first");
    }

    std::ifstream input(path, std::ios::binary);
    assert(input);
    const std::string bytes(std::istreambuf_iterator<char>{input}, {});
    input.close();
    std::filesystem::remove(path);
    const std::string_view table(bytes);
    const auto footer = Footer::Decode(table.substr(table.size() - Footer::FOOTER_SIZE),
                                       table.size());
    assert(footer.max_seq == 42 && footer.filter_handle.size == 13);
    const auto filter = BloomFilter::Decode(
        table.substr(footer.filter_handle.offset, footer.filter_handle.size));
    for (const auto key : {"", "a", "b", "c"}) assert(filter.MayContain(key));
    const auto index = SparseIndex::Decode(
        table.substr(footer.index_handle.offset, footer.index_handle.size));
    assert(index.Size() == 3);
    const auto first = index.Find("a").value();
    const auto middle = index.Find("b").value();
    const auto last = index.Find("c").value();
    assert(first.offset == 0 && first.size == 21 + 5 + 22 + 4);
    assert(middle.offset == first.size && middle.size == 22 + large.size() + 4);
    assert(last.offset == middle.offset + middle.size && last.size == 22 + 4 + 4);
    assert(last.offset + last.size == footer.filter_handle.offset);
    assert(footer.filter_handle.offset + footer.filter_handle.size == footer.index_handle.offset);
    assert(!index.Find("d"));

    std::string value;
    DataBlockReader reader(bytes.substr(first.offset, first.size));
    assert(reader.Get("", value) == LookupResult::FOUND && value == "first");
    assert(reader.Get("a", value) == LookupResult::DELETED);
    DataBlockReader oversized(bytes.substr(middle.offset, middle.size));
    assert(oversized.Get("b", value) == LookupResult::FOUND && value == large);
    DataBlockReader tail(bytes.substr(last.offset, last.size));
    assert(tail.Get("c", value) == LookupResult::FOUND && value == "last");
}

void TestReaderErrors() {
    const auto path = (std::filesystem::temp_directory_path() /
                       ("minilsm-reader-" + std::to_string(getpid()) + ".db")).string();
    auto write = [&](const std::string& bytes) {
        WritableFile file;
        file.OpenExclusive(path);
        file.WriteAll(bytes.data(), bytes.size());
        file.Close();
    };
    auto reject = [&](const std::string& bytes) {
        write(bytes);
        ExpectError([&] { SSTableReader reader(path); });
        std::filesystem::remove(path);
    };
    reject("short");
    reject(SparseIndex{}.Encode() + Footer{{0, 8}, {}, 0}.Encode());

    DataBlockBuilder block;
    block.Add(EncodeRecord(1, 1, "a", "first"));
    const auto first = block.Finish();
    block.Reset();
    block.Add(EncodeRecord(1, 2, "b", "second"));
    const auto second = block.Finish();
    const auto payload = first + second;
    SparseIndex index;
    index.Add("a", 0, first.size());
    index.Add("b", first.size(), second.size());
    auto encoded = index.Encode();
    auto footer = Footer{{payload.size(), encoded.size()}, {}, 2}.Encode();
    auto damaged = payload + encoded + footer;
    damaged.back() ^= 1;
    reject(damaged);
    damaged = payload + encoded + footer;
    damaged[payload.size()] ^= 1;
    reject(damaged);

    // A lookup in the second block should never decode the corrupt first block.
    damaged = payload + encoded + footer;
    damaged[0] ^= 1;
    write(damaged);
    std::string result;
    {
        BlockCache cache(4096);
        SSTableReader reader(path, 1, cache);
        assert(reader.Get("b", result) == LookupResult::FOUND && result == "second");
        ExpectError([&] { reader.Get("a", result); });
        ExpectError([&] { reader.Get("a", result); });
        assert(cache.GetStats().misses == 3 && cache.GetStats().bytes == second.size());
    }
    std::filesystem::remove(path);

    BloomFilter filter(32);
    filter.Add("a");
    filter.Add("b");
    const auto bits = filter.Encode();
    const Footer with_filter{{payload.size() + bits.size(), encoded.size()},
                             {payload.size(), bits.size()}, 2};
    damaged = payload + bits + encoded + with_filter.Encode();
    damaged[payload.size() + 1] ^= 1;
    reject(damaged);

    // A negative probe must skip the candidate block, even when it is corrupt.
    damaged = payload + bits + encoded + with_filter.Encode();
    damaged[0] ^= 1;
    write(damaged);
    {
        SSTableReader reader(path);
        assert(!filter.MayContain("0"));
        assert(reader.Get("0", result) == LookupResult::NOT_FOUND);
        ExpectError([&] { reader.Get("a", result); });
    }
    std::filesystem::remove(path);

    // Keep the filter valid so the lookup reaches data handle validation.
    SparseIndex overlap;
    overlap.Add("a", 0, first.size());
    overlap.Add("b", first.size(), second.size() + 1);
    write(payload + bits + overlap.Encode() + with_filter.Encode());
    {
        SSTableReader reader(path);
        ExpectError([&] { reader.Get("b", result); });
    }
    std::filesystem::remove(path);
}
} // namespace

int main() {
    TestIndex();
    std::cout << "[PASS] 1. Sparse index round trip, lookup and malformed entries\n";
    TestLayout();
    std::cout << "[PASS] 2. Footer with and without filter, 64-bit fields\n";
    TestCorruption();
    std::cout << "[PASS] 3. Footer length, CRC, magic and version\n";
    TestBounds();
    std::cout << "[PASS] 4. Metadata gaps, overlaps and overflow\n";
    TestBuilder();
    std::cout << "[PASS] 5. SSTable builder state, disk layout and indexed block reads\n";
    TestReaderErrors();
    std::cout << "[PASS] 6. SSTable reader rejects corruption and metadata overlap\n";
}
