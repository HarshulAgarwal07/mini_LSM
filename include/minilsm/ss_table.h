#pragma once

#include "minilsm/data_block.h"
#include "minilsm/block_cache.h"
#include "minilsm/writable_file.h"
#include "minilsm/record_codec.h"
#include "minilsm/bloom_filter.h"
#include <crc32c/crc32c.h>
#include <algorithm>
#include <fstream>
#include <cstddef>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct BlockHandle {
    uint64_t offset;
    uint64_t size;
};

struct IndexEntry {
    std::string last_key;
    BlockHandle handle;
};

class SparseIndex {
private:
    std::vector<IndexEntry> entries_;
    
public:
    void Add(const std::string& last_key,
             uint64_t offset,
             uint64_t size) {

        if(size == 0 || (!Empty() && entries_.back().last_key >= last_key)) // new last_key > old_lsat key for maintainign sorted order;
            throw std::invalid_argument("Invalid index entry");
        
        entries_.push_back({last_key, {offset, size}});
    }

    std::size_t LowerBound(std::string_view target) const {
        const auto it = std::lower_bound(
            entries_.begin(), entries_.end(), target,
            [](const IndexEntry& entry, std::string_view key) {
                return entry.last_key < key;
            });
        return static_cast<std::size_t>(it - entries_.begin());
    }

    const BlockHandle& HandleAt(std::size_t position) const {
        return entries_.at(position).handle;
    }

    std::optional<BlockHandle> Find(std::string_view target) const {
        const auto position = LowerBound(target);
        if (position == Size()) return std::nullopt;
        return HandleAt(position);
    }

    // Native-endian count, repeated (key length, key, offset, size), then CRC32C.
    std::string Encode() const {
        if (Size() > std::numeric_limits<uint32_t>::max()) {
            throw std::length_error("Too many sparse index entries");
        }

        std::string buffer;
        auto append = [&](auto field) {
            buffer.append(reinterpret_cast<const char*>(&field), sizeof(field));
        };

        append(static_cast<uint32_t>(Size()));
        for (const auto& entry : entries_) {
            if (entry.last_key.size() > MAX_KEY_SIZE) {
                throw std::length_error("Sparse index key exceeds limit");
            }
            append(static_cast<uint32_t>(entry.last_key.size()));
            buffer.append(entry.last_key);
            append(entry.handle.offset);
            append(entry.handle.size);
        }
        append(crc32c::Crc32c(buffer));
        return buffer;
    }

    static SparseIndex Decode(std::string_view data) {
        if (data.size() < 2 * sizeof(uint32_t)) {
            throw std::runtime_error("Truncated sparse index");
        }

        uint32_t stored_crc;
        const auto payload_size = data.size() - sizeof(stored_crc);
        std::memcpy(&stored_crc, data.data() + payload_size, sizeof(stored_crc));
        data.remove_suffix(sizeof(stored_crc));
        if (crc32c::Crc32c(data.data(), data.size()) != stored_crc) {
            throw std::runtime_error("Sparse index checksum mismatch");
        }

        auto read = [&](auto& field) {
            if (data.size() < sizeof(field)) {
                throw std::runtime_error("Truncated sparse index field");
            }
            std::memcpy(&field, data.data(), sizeof(field));
            data.remove_prefix(sizeof(field));
        };

        uint32_t count;
        read(count);
        constexpr std::size_t MIN_ENTRY_SIZE = sizeof(uint32_t) + 2 * sizeof(uint64_t);
        if (count > data.size() / MIN_ENTRY_SIZE) {
            throw std::runtime_error("Invalid sparse index entry count");
        }

        SparseIndex index;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t key_len;
            read(key_len);
            if (key_len > MAX_KEY_SIZE || key_len > data.size()) {
                throw std::runtime_error("Invalid sparse index key length");
            }
            const auto key = data.substr(0, key_len);
            data.remove_prefix(key_len);

            BlockHandle handle;
            read(handle.offset);
            read(handle.size);
            index.Add(std::string(key), handle.offset, handle.size);
        }
        if (!data.empty()) {
            throw std::runtime_error("Trailing bytes in sparse index");
        }
        return index;
    }

    std::size_t Size() const {
        return entries_.size();
    }

    bool Empty() const {
        return entries_.empty();
    }

    bool BeyondLastKey(std::string_view key) const {
        return entries_.empty() || key > entries_.back().last_key;
    }
};

struct Footer {
    static constexpr uint64_t MAGIC = 0x4D494E494C534D31ULL;
    static constexpr uint32_t VERSION = 1;
    static constexpr std::size_t FOOTER_SIZE = 56;

    BlockHandle index_handle{};
    BlockHandle filter_handle{};
    uint64_t max_seq = 0;

    std::string Encode() const {
        std::string buffer;
        buffer.reserve(FOOTER_SIZE);
        auto append = [&](auto field) {
            buffer.append(reinterpret_cast<const char*>(&field), sizeof(field));
        };

        append(MAGIC);
        append(VERSION);
        append(index_handle.offset);
        append(index_handle.size);
        append(filter_handle.offset);
        append(filter_handle.size);
        append(max_seq);
        append(crc32c::Crc32c(buffer));
        return buffer;
    }

    static Footer Decode(std::string_view data, uint64_t file_size) {
        if (data.size() != FOOTER_SIZE || file_size < FOOTER_SIZE) {
            throw std::runtime_error("Invalid SSTable footer size");
        }

        uint32_t stored_crc;
        data.remove_suffix(sizeof(stored_crc));
        std::memcpy(&stored_crc, data.data() + data.size(), sizeof(stored_crc));
        if (crc32c::Crc32c(data.data(), data.size()) != stored_crc) {
            throw std::runtime_error("SSTable footer checksum mismatch");
        }

        // Fields are packed in native byte order, just like the sparse index.
        auto read = [&](auto& field) {
            std::memcpy(&field, data.data(), sizeof(field));
            data.remove_prefix(sizeof(field));
        };
        uint64_t magic;
        uint32_t version;
        read(magic);
        read(version);
        if (magic != MAGIC) throw std::runtime_error("Invalid SSTable magic");
        if (version != VERSION) throw std::runtime_error("Unsupported SSTable version");

        Footer footer;
        auto& index = footer.index_handle;
        auto& filter = footer.filter_handle;
        read(index.offset);
        read(index.size);
        read(filter.offset);
        read(filter.size);
        read(footer.max_seq);

        // [data blocks][optional filter][index][footer]. Check before subtracting.
        const uint64_t footer_offset = file_size - FOOTER_SIZE;
        if (index.size < 2 * sizeof(uint32_t) || index.offset > footer_offset ||
            index.size != footer_offset - index.offset) {
            throw std::runtime_error("Invalid SSTable index handle");
        }
        if (filter.size == 0) {
            if (filter.offset != 0) throw std::runtime_error("Invalid absent filter offset");
        } else if (filter.offset > index.offset || filter.size != index.offset - filter.offset) {
            throw std::runtime_error("Invalid SSTable filter handle");
        }
        return footer;
    }
};

class SSTableBuilder {
private:
    WritableFile& file_;

    DataBlockBuilder block_;
    SparseIndex index_;

    uint64_t offset_ = 0;
    uint64_t max_seq_ = 0;

    std::string last_key_;
    bool finished_ = false;

    BloomFilter filter_;

    void FlushBlock() {
        if(block_.Empty())
            return;

        std::string checked_block = block_.Finish();
        file_.WriteAll(checked_block.data(), checked_block.size());

        index_.Add(last_key_, offset_, checked_block.size());
        offset_ += checked_block.size();    

        block_.Reset();
    }

public:
    explicit SSTableBuilder(WritableFile& file, std::size_t expected_keys)
        : file_(file), filter_(expected_keys) {}

    void Add(const std::string& key,
             const std::string& value,
             uint64_t seq_num,
             bool is_deleted) {
        if (finished_) {
            throw std::logic_error("Cannot Add() after Finish()");
        }
        // An empty key is valid, so use the builder state to detect the first record.
        if ((!block_.Empty() || !index_.Empty()) && key <= last_key_) {
            throw std::invalid_argument("SSTable keys must be strictly increasing");
        }
        if (key.size() > MAX_KEY_SIZE || (!is_deleted && value.size() > MAX_VAL_SIZE)) {
            throw std::length_error("SSTable record exceeds codec limits");
        }

        const auto encoded_record = is_deleted ? EncodeRecord(0, seq_num, key, "")
                                               : EncodeRecord(1, seq_num, key, value);
        if (!block_.CanFit(encoded_record.size())) {
            FlushBlock();
        }

        block_.Add(encoded_record);
        filter_.Add(key);
        last_key_ = key;
        max_seq_ = std::max(max_seq_, seq_num);
    }

    void Finish() {
        if (finished_) {
            throw std::logic_error("SSTable already finished");
        }
        if (block_.Empty() && index_.Empty()) {
            throw std::logic_error("Cannot finish an empty SSTable");
        }

        FlushBlock();
        
        Footer footer;

        const auto encoded_filter = filter_.Encode();
        footer.filter_handle = {offset_, encoded_filter.size()};
        file_.WriteAll(encoded_filter.data(), encoded_filter.size());
        offset_ += encoded_filter.size();
        
        const auto encoded_index = index_.Encode();
        footer.index_handle = {offset_, encoded_index.size()};
        footer.max_seq = max_seq_;
        file_.WriteAll(encoded_index.data(), encoded_index.size());
        offset_ += encoded_index.size();

        const auto encoded_footer = footer.Encode();
        file_.WriteAll(encoded_footer.data(), encoded_footer.size());
        offset_ += encoded_footer.size();

        finished_ = true;
    }
};

class SSTableReader {
private:
    BlockCache* cache_ = nullptr; // Owned by MiniLSM, outlives the readers.
    uint64_t table_id_ = 0;
    std::ifstream file_;
    uint64_t file_size_ = 0;

    Footer footer_;
    SparseIndex index_;
    std::optional<BloomFilter> filter_;

    std::string ReadBlock(BlockHandle handle) {
        if (handle.size == 0 || handle.offset > file_size_ ||
            handle.size > file_size_ - handle.offset) {
            throw std::runtime_error("SSTable block outside file");
        }

        std::string buffer;
        if (handle.size > buffer.max_size() ||
            handle.size > static_cast<uint64_t>(std::numeric_limits<std::streamsize>::max())) {
            throw std::runtime_error("SSTable block too large to read");
        }
        // file_size_ came from tellg(), so every validated offset fits streamoff.
        if (!file_.seekg(static_cast<std::streamoff>(handle.offset), std::ios::beg)) {
            throw std::runtime_error("SSTable seek failed");
        }
        buffer.resize(static_cast<std::size_t>(handle.size));
        if (!file_.read(buffer.data(), static_cast<std::streamsize>(buffer.size()))) {
            throw std::runtime_error("Incomplete SSTable block read");
        }
        return buffer;
    }

    void ValidateDataHandle(const BlockHandle& handle) const {
        // A data block must end before the first metadata region.
        const auto data_end = footer_.filter_handle.size == 0
                            ? footer_.index_handle.offset : footer_.filter_handle.offset;
        constexpr uint64_t MIN_BLOCK_SIZE = 21 + sizeof(uint32_t);
        if (handle.size < MIN_BLOCK_SIZE || handle.offset > data_end ||
            handle.size > data_end - handle.offset) {
            throw std::runtime_error("Invalid SSTable data block handle");
        }
    }

public:
    explicit SSTableReader(const std::string& path)
        : file_(path, std::ios::binary | std::ios::ate) {
        if (!file_) throw std::runtime_error("Cannot open SSTable: " + path);
        const std::streamoff end = file_.tellg();
        if (end < 0) throw std::runtime_error("Cannot determine SSTable size: " + path);
        file_size_ = static_cast<uint64_t>(end);
        if (file_size_ < Footer::FOOTER_SIZE) {
            throw std::runtime_error("Truncated SSTable footer");
        }

        const BlockHandle tail{file_size_ - Footer::FOOTER_SIZE, Footer::FOOTER_SIZE};
        footer_ = Footer::Decode(ReadBlock(tail), file_size_);
        if(footer_.filter_handle.size != 0){
            filter_ = BloomFilter::Decode(ReadBlock(footer_.filter_handle));
        }

        index_ = SparseIndex::Decode(ReadBlock(footer_.index_handle));
        if (index_.Empty()) throw std::runtime_error("Empty SSTable index");
    }

    SSTableReader(const std::string& path, uint64_t table_id, BlockCache& cache)
        : SSTableReader(path) {
        table_id_ = table_id;
        cache_ = &cache;
    }

    const SparseIndex& Index() const {
        return index_;
    }

    DataBlockReader ReadDataBlock(std::size_t position) {
        const auto& handle = index_.HandleAt(position);
        ValidateDataHandle(handle);
        return DataBlockReader(ReadBlock(handle));
    }

    LookupResult Get(std::string_view key, std::string& value) {
        if(index_.BeyondLastKey(key)){
            return LookupResult::NOT_FOUND;
        }
        if(filter_ && !filter_->MayContain(key)){
            return LookupResult::NOT_FOUND;
        }
        const auto handle = index_.Find(key);
        if (!handle) return LookupResult::NOT_FOUND;

        ValidateDataHandle(*handle);

        const BlockCache::Key cache_key{table_id_, handle->offset};
        const bool cacheable = cache_ && cache_->CanCache(handle->size);
        if (cacheable) {
            if (const auto* cached = cache_->Find(cache_key)) {
                if (cached->EncodedSize() != handle->size) {
                    throw std::runtime_error("Inconsistent SSTable block size");
                }
                return cached->Get(key, value);
            }
        }

        DataBlockReader block(ReadBlock(*handle));
        const auto result = block.Get(key, value);
        if (cacheable) cache_->Insert(cache_key, std::move(block));
        return result;
    }

    uint64_t MaxSeq() const {
        return footer_.max_seq;
    }
};


class SSTableIterator final : public Iterator {
private:
    SSTableReader& reader_;

    std::size_t block_index_ = 0;

    std::optional<DataBlockReader> block_;
    std::optional<DataBlockIterator> block_iter_;

    void LoadBlock(std::size_t position){
        block_iter_.reset();
        block_.reset();

        block_index_ = position;
        if(position >= reader_.Index().Size())
            return;
        
        block_.emplace(reader_.ReadDataBlock(position));
        block_iter_.emplace(*block_);
    }

public:
    explicit SSTableIterator(SSTableReader& reader): 
    reader_(reader){}

    SSTableIterator(const SSTableIterator&) = delete;
    SSTableIterator& operator=(const SSTableIterator&) = delete;

    SSTableIterator(SSTableIterator&&) = delete;
    SSTableIterator& operator=(SSTableIterator&&) = delete;

    void Seek(const std::string& target) override{
        LoadBlock(reader_.Index().LowerBound(target));
        if(block_iter_){
            block_iter_->Seek(target);
        }
    }

    void Next() override{
        assert(Valid());
        block_iter_->Next();
        if(block_iter_->Valid()){
            return;
        }

        LoadBlock(block_index_ + 1);
        if(block_iter_){
            block_iter_->Seek("");
        }
    }

    bool Valid() const override{
        return block_iter_ && block_iter_->Valid();
    }

    std::string_view Key() const override{
        assert(Valid());
        return block_iter_->Key();
    }

    std::string_view Value() const override{
        assert(Valid());
        return block_iter_->Value();
    }

    uint64_t SeqNum() const override{
        assert(Valid());
        return block_iter_->SeqNum();
    }

    bool IsDeleted() const override{
        assert(Valid());
        return block_iter_->IsDeleted();
    }
};



