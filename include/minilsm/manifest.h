#pragma once

#include "minilsm/writable_file.h"
#include "minilsm/record_codec.h"

#include <crc32c/crc32c.h>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>
#include <optional>

struct SSTableMeta{
    uint64_t sstable_id = 0;
    std::string min_key;
    std::string max_key;
    uint64_t table_size = 0;
};

struct Manifest{
    static constexpr uint64_t MAGIC = 0x4D414E4946455354ULL; // MANIFEST
    static constexpr uint32_t VERSION = 1;

    uint64_t next_seq = 1;
    std::optional<uint64_t> next_sst_id = 0;
    std::vector<std::vector<SSTableMeta>> levels;

    std::string Encode() const {
        if (levels.size() > std::numeric_limits<uint32_t>::max()) {
            throw std::length_error("Too many manifest levels");
        }

        std::string buffer;
        auto append = [&](auto field) {
            buffer.append(reinterpret_cast<const char*>(&field), sizeof(field));
        };

        append(MAGIC);
        append(VERSION);
        append(next_seq);
        append(static_cast<uint8_t>(next_sst_id.has_value()));
        if (next_sst_id) append(*next_sst_id);

        append(static_cast<uint32_t>(levels.size()));
        for (const auto& level : levels) {
            if (level.size() > std::numeric_limits<uint32_t>::max()) {
                throw std::length_error("Too many SSTables in manifest level");
            }
            append(static_cast<uint32_t>(level.size()));
            for (const auto& table : level) {
                if (table.min_key.size() > MAX_KEY_SIZE || table.max_key.size() > MAX_KEY_SIZE) {
                    throw std::length_error("Manifest key exceeds limit");
                }
                append(table.sstable_id);
                append(static_cast<uint32_t>(table.min_key.size()));
                append(static_cast<uint32_t>(table.max_key.size()));
                append(table.table_size);
                buffer.append(table.min_key);
                buffer.append(table.max_key);
            }
        }
        append(crc32c::Crc32c(buffer));
        return buffer;
    }

    // The caller must retain the WAL and input SSTables until publication succeeds.
    void Publish(bool durable) const {
        const auto bytes = Encode();
        WritableFile file;
        file.OpenExclusive("MANIFEST.tmp");
        try {
            file.WriteAll(bytes.data(), bytes.size());
            if (durable) file.SyncFile();
            file.Close();
            WritableFile::RenameReplace("MANIFEST.tmp", "MANIFEST");
        } catch (...) {
            // Best effort only. Preserve the original error and never unlink MANIFEST.
            ::unlink("MANIFEST.tmp");
            throw;
        }
        if (durable) WritableFile::SyncDir(".");
    }

    static Manifest Load() {
        std::ifstream file("MANIFEST", std::ios::binary | std::ios::ate);
        const std::streamoff size = file.tellg();
        if (size < 0) throw std::runtime_error("Cannot open or size MANIFEST");
        std::string bytes(static_cast<std::size_t>(size), '\0');
        file.seekg(0);
        if (!file.read(bytes.data(), size)) throw std::runtime_error("Cannot read MANIFEST");
        return Decode(bytes);
    }

    static Manifest Decode(std::string_view data) {
        uint32_t stored_crc;
        if (data.size() < sizeof(stored_crc)) {
            throw std::runtime_error("Truncated manifest checksum");
        }
        data.remove_suffix(sizeof(stored_crc));
        std::memcpy(&stored_crc, data.data() + data.size(), sizeof(stored_crc));
        if (crc32c::Crc32c(data.data(), data.size()) != stored_crc) {
            throw std::runtime_error("Manifest checksum mismatch");
        }

        auto read = [&](auto& field) {
            if (data.size() < sizeof(field)) {
                throw std::runtime_error("Truncated manifest field");
            }
            std::memcpy(&field, data.data(), sizeof(field));
            data.remove_prefix(sizeof(field));
        };
        auto read_key = [&](uint32_t length) {
            if (length > MAX_KEY_SIZE || length > data.size()) {
                throw std::runtime_error("Invalid manifest key length");
            }
            std::string key(data.substr(0, length));
            data.remove_prefix(length);
            return key;
        };

        uint64_t magic;
        uint32_t version;
        read(magic);
        read(version);
        if (magic != MAGIC) throw std::runtime_error("Invalid manifest magic");
        if (version != VERSION) throw std::runtime_error("Unsupported manifest version");

        Manifest manifest;
        read(manifest.next_seq);
        uint8_t has_id;
        read(has_id);
        if (has_id > 1) throw std::runtime_error("Invalid manifest ID flag");
        if (has_id) {
            uint64_t id;
            read(id);
            manifest.next_sst_id = id;
        } else {
            manifest.next_sst_id.reset();
        }

        uint32_t level_count;
        read(level_count);
        if (level_count > data.size() / sizeof(uint32_t)) {
            throw std::runtime_error("Invalid manifest level count");
        }

        constexpr std::size_t MIN_ENTRY_SIZE = 2 * sizeof(uint64_t) + 2 * sizeof(uint32_t);
        std::unordered_set<uint64_t> ids;
        for (uint32_t i = 0; i < level_count; ++i) {
            uint32_t table_count;
            read(table_count);
            if (table_count > data.size() / MIN_ENTRY_SIZE) {
                throw std::runtime_error("Invalid manifest SSTable count");
            }

            auto& level = manifest.levels.emplace_back();
            for (uint32_t j = 0; j < table_count; ++j) {
                auto& table = level.emplace_back();
                read(table.sstable_id);
                if (!ids.insert(table.sstable_id).second) {
                    throw std::runtime_error("Duplicate manifest SSTable ID");
                }

                uint32_t min_len, max_len;
                read(min_len);
                read(max_len);
                read(table.table_size);
                table.min_key = read_key(min_len);
                table.max_key = read_key(max_len);
                if (table.min_key > table.max_key) {
                    throw std::runtime_error("Invalid manifest key range");
                }
                // L0 preserves flush order and allows overlapping ranges.
                if (i > 0 && j > 0 && level[j - 1].max_key >= table.min_key) {
                    throw std::runtime_error("Unsorted or overlapping manifest ranges");
                }
            }
        }
        if (!data.empty()) throw std::runtime_error("Trailing bytes in manifest");
        return manifest;
    }
};
