#include "minilsm/bloom_filter.h"

#include <cassert>
#include <iostream>

void ExpectInvalidFilter(std::string_view bytes) {
    try {
        BloomFilter::Decode(bytes);
        assert(false && "Malformed filter accepted");
    } catch (const std::runtime_error&) {}
}

int main() {
    const auto empty = BloomFilter(0).Encode();
    assert(empty.size() == 13);
    assert(!BloomFilter::Decode(empty).MayContain(""));
    try {
        BloomFilter invalid((std::numeric_limits<std::size_t>::max() - 7) / 10 + 1);
        assert(false && "Unsafe filter size");
    } catch (const std::length_error&) {}
    std::cout << "[PASS] 1. Minimum filter size and overflow guard\n";

    BloomFilter filter(1000);
    const std::string binary("a\0\xff", 3);
    filter.Add("");
    filter.Add(binary);
    for (int i = 0; i < 998; ++i) filter.Add(std::to_string(i));
    const auto bytes = filter.Encode();
    assert(bytes.size() == 1255);
    const auto restored = BloomFilter::Decode(bytes);
    assert(restored.Encode() == bytes);
    assert(restored.MayContain("") && restored.MayContain(binary));
    for (int i = 0; i < 998; ++i) assert(restored.MayContain(std::to_string(i)));
    std::cout << "[PASS] 2. Filter round trip preserves all keys\n";

    for (std::size_t i = 0; i < empty.size(); ++i) {
        ExpectInvalidFilter(empty.substr(0, i));
        auto corrupt = empty;
        corrupt[i] ^= 1;
        ExpectInvalidFilter(corrupt);
    }
    auto unsupported = empty;
    unsupported[0] = 2;
    const auto size = unsupported.size() - sizeof(uint32_t);
    const auto crc = crc32c::Crc32c(unsupported.data(), size);
    std::memcpy(unsupported.data() + size, &crc, sizeof(crc));
    ExpectInvalidFilter(unsupported);
    std::cout << "[PASS] 3. Truncated, corrupt and unsupported filters rejected\n";
}
