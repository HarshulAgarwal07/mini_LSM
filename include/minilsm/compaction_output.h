#pragma once

#include "minilsm/manifest.h"
#include "minilsm/record_codec.h"
#include "minilsm/ss_table.h"
#include "minilsm/writable_file.h"

#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct CompactionOutput {
    std::vector<SSTableMeta> tables;
    std::optional<uint64_t> next_sst_id;
};

// One writer per merge group. Only the caller can make these files live by
// publishing a new MANIFEST. On failure, recovery reclaims unreferenced files.
class CompactionOutputWriter {
public:
    static constexpr uint64_t TARGET_SSTABLE_SIZE = 16ULL * 1024 * 1024;

    CompactionOutputWriter(std::optional<uint64_t> next_id, bool durable,
                           uint64_t target = TARGET_SSTABLE_SIZE)
        : output_{{}, next_id}, durable_(durable), target_(target) {
        if (!target_) throw std::invalid_argument("Zero compaction output target");
    }

    CompactionOutputWriter(const CompactionOutputWriter&) = delete;
    CompactionOutputWriter& operator=(const CompactionOutputWriter&) = delete;

    void Add(std::string_view key, std::string_view value, uint64_t seq, bool deleted) {
        if (closed_) throw std::logic_error("Compaction writer closed");
        // If any operation throws, Finish must not return a partial group.
        closed_ = true;
        if (deleted) value = {};
        if (key.size() > MAX_KEY_SIZE || value.size() > MAX_VAL_SIZE) {
            throw std::length_error("Compaction record exceeds codec limits");
        }
        if ((!records_.empty() && key <= records_.back().key) ||
            (records_.empty() && !output_.tables.empty() && key <= output_.tables.back().max_key)) {
            throw std::invalid_argument("Compaction keys must be strictly increasing");
        }

        const uint64_t bytes = RECORD_HEADER_SIZE + key.size() + value.size();
        if (!records_.empty() && bytes > target_ - buffered_bytes_) WriteTable();
        records_.push_back({std::string(key), std::string(value), seq, deleted});
        buffered_bytes_ += bytes;
        // A single oversized record occupies its own table.
        if (buffered_bytes_ >= target_) WriteTable();
        closed_ = false;
    }

    CompactionOutput Finish() {
        if (closed_) throw std::logic_error("Compaction writer closed");
        closed_ = true;
        if (!records_.empty()) WriteTable();
        if (durable_ && !output_.tables.empty()) WritableFile::SyncDir(".");
        return std::move(output_);
    }

private:
    struct Record {
        std::string key, value;
        uint64_t seq;
        bool deleted;
    };

    // Own one table of records so the builder can size its Bloom filter exactly.
    std::vector<Record> records_;
    CompactionOutput output_;
    const bool durable_;
    const uint64_t target_;
    uint64_t buffered_bytes_ = 0;
    bool closed_ = false;

    void WriteTable() {
        if (!output_.next_sst_id) throw std::overflow_error("SSTable IDs exhausted");
        const uint64_t id = *output_.next_sst_id;
        const std::string path = "sst_" + std::to_string(id) + ".db";
        const std::string tmp = path + ".tmp";
        WritableFile file;
        file.OpenExclusive(tmp);
        SSTableBuilder builder(file, records_.size());
        for (const auto& record : records_) {
            builder.Add(record.key, record.value, record.seq, record.deleted);
        }
        builder.Finish();
        if (durable_) file.SyncFile();
        file.Close();
        WritableFile::RenameNoReplace(tmp, path);
        output_.tables.push_back({id, records_.front().key, records_.back().key,
                                  std::filesystem::file_size(path)});
        if (id == UINT64_MAX) output_.next_sst_id.reset();
        else output_.next_sst_id = id + 1;
        records_.clear();
        buffered_bytes_ = 0;
    }
};
