#pragma once

#include <crc32c/crc32c.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <vector>

class BloomFilter {
private:
    // Bump the version if hashing, probe count or bit numbering changes.
    static constexpr uint8_t FORMAT_VERSION = 1;
    static constexpr std::size_t MIN_BYTES = 8;
    static constexpr std::size_t BITS_PER_KEY = 10;
    static constexpr std::size_t HASH_PROBES = 7;

    std::vector<uint8_t> bits_;

    static constexpr uint64_t FNV_PRIME = 1099511628211ULL;
    static constexpr uint64_t SEED1 = 14695981039346656037ULL;
    static constexpr uint64_t SEED2 = 0x9E3779B97F4A7C15ULL;

    uint64_t Hash(std::string_view key, uint64_t seed) const {
        uint64_t hash = seed;
        for (char c : key) {
            hash ^= static_cast<unsigned char>(c);
            hash *= FNV_PRIME;
        }
        return hash;
    }

    void SetBit(std::size_t position) {
        std::size_t byte_index = position / 8;
        std::size_t bit_index = position % 8;

        bits_[byte_index] |= (1u << bit_index);
    }

    bool GetBit(std::size_t position) const {
        std::size_t byte_index = position / 8;
        std::size_t bit_index = position % 8;

        return bits_[byte_index] & (1u << bit_index);
    }

public:
    explicit BloomFilter(std::size_t expected_keys) {
        if (expected_keys > (std::numeric_limits<std::size_t>::max() - 7) / BITS_PER_KEY) {
            throw std::length_error("Bloom filter size overflow");
        }
        std::size_t total_bits = expected_keys * BITS_PER_KEY;
        std::size_t total_bytes = (total_bits + 7)/8;

        total_bytes = std::max<std::size_t>(total_bytes, MIN_BYTES);
        bits_.resize(total_bytes, 0);
    }

    void Add(std::string_view key) {
        uint64_t h1 = Hash(key, SEED1);
        uint64_t h2 = Hash(key, SEED2) | 1ULL;

        std::size_t total_bits = bits_.size() * 8;

        for(uint8_t i=0; i<HASH_PROBES;i++){
            std::size_t pos = (h1 + i*h2) % total_bits;
            SetBit(pos);
        }
    }

    bool MayContain(std::string_view key) const {
        uint64_t h1 = Hash(key, SEED1);
        uint64_t h2 = Hash(key, SEED2) | 1ULL;

        std::size_t total_bits = bits_.size() * 8;

        for(uint8_t i=0; i<HASH_PROBES;i++){
            std::size_t pos = (h1 + i*h2) % total_bits;
            if(!GetBit(pos))
                return false;
        }
        return true;
    }

    // The SSTable footer supplies the total filter length.
    std::string Encode() const {
        std::string buffer(1, static_cast<char>(FORMAT_VERSION));
        buffer.append(reinterpret_cast<const char*>(bits_.data()), bits_.size());
        const uint32_t crc = crc32c::Crc32c(buffer);
        buffer.append(reinterpret_cast<const char*>(&crc), sizeof(crc));
        return buffer;
    }

    static BloomFilter Decode(std::string_view data) {
        if (data.size() < 1 + MIN_BYTES + sizeof(uint32_t)) {
            throw std::runtime_error("Truncated Bloom filter");
        }
        uint32_t stored_crc;
        const auto payload_size = data.size() - sizeof(stored_crc);
        std::memcpy(&stored_crc, data.data() + payload_size, sizeof(stored_crc));
        data.remove_suffix(sizeof(stored_crc));
        if (crc32c::Crc32c(data.data(), data.size()) != stored_crc) {
            throw std::runtime_error("Bloom filter checksum mismatch");
        }
        if (static_cast<uint8_t>(data.front()) != FORMAT_VERSION) {
            throw std::runtime_error("Unsupported Bloom filter version");
        }
        data.remove_prefix(1);
        if (data.size() > std::numeric_limits<std::size_t>::max() / 8) {
            throw std::length_error("Bloom filter bit count overflow");
        }

        BloomFilter filter(0);
        filter.bits_.assign(data.begin(), data.end());
        return filter;
    }
};
