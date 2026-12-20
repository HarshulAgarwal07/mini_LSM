#pragma once

#include "minilsm/data_block.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <unordered_map>
#include <utility>

// One cache per database. SSTable IDs must remain unique for its lifetime.
class BlockCache {
public:
    static constexpr std::size_t DEFAULT_CAPACITY = 4 * 1024 * 1024;

    struct Key {
        uint64_t table_id;
        uint64_t offset;

        bool operator==(const Key& other) const noexcept {
            return table_id == other.table_id && offset == other.offset;
        }
    };

    struct Stats {
        uint64_t hits = 0;
        uint64_t misses = 0;
        uint64_t evictions = 0;
        std::size_t bytes = 0;
    };

private:
    struct Hash {
        std::size_t operator()(Key key) const noexcept {
            const auto h = std::hash<uint64_t>{}(key.table_id);
            return h ^ (std::hash<uint64_t>{}(key.offset) + 0x9e3779b9u + (h << 6) + (h >> 2));
        }
    };

    struct Entry {
        Key key;
        DataBlockReader block;
    };

    const std::size_t capacity_;
    Stats stats_;
    std::list<Entry> lru_; // Most recently used at the front.
    std::unordered_map<Key, std::list<Entry>::iterator, Hash> index_;

public:
    explicit BlockCache(std::size_t capacity) : capacity_(capacity) {}
    BlockCache(const BlockCache&) = delete;
    BlockCache& operator=(const BlockCache&) = delete;

    Stats GetStats() const { return stats_; }
    bool CanCache(uint64_t size) const { return size <= capacity_; }

    // Borrowed until eviction. The caller finishes the lookup before another insert.
    const DataBlockReader* Find(Key key) {
        auto it = index_.find(key);
        if (it == index_.end()) {
            ++stats_.misses;
            return nullptr;
        }
        ++stats_.hits;
        lru_.splice(lru_.begin(), lru_, it->second);
        return &it->second->block;
    }

    // Charge the serialized block size, including the checksum, excluding metadata.
    void Insert(Key key, DataBlockReader block) {
        const auto size = block.EncodedSize();
        if (!CanCache(size)) return;

        auto [it, inserted] = index_.try_emplace(key);
        if (!inserted) {
            // A second insertion of the same immutable block only refreshes recency.
            lru_.splice(lru_.begin(), lru_, it->second);
            return;
        }
        try {
            lru_.push_front({key, std::move(block)});
        } catch (...) {
            index_.erase(it);
            throw;
        }
        it->second = lru_.begin();

        while (stats_.bytes > capacity_ - size) {
            const auto& oldest = lru_.back();
            stats_.bytes -= oldest.block.EncodedSize();
            index_.erase(oldest.key);
            lru_.pop_back();
            ++stats_.evictions;
        }
        stats_.bytes += size;
    }
};
