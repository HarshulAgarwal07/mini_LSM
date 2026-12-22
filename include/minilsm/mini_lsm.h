#pragma once

#include<crc32c/crc32c.h>
#include "minilsm/manifest.h"
#include "minilsm/compaction.h"
#include "minilsm/entry.h"
#include "minilsm/writable_file.h"
#include "minilsm/record_codec.h"
#include "minilsm/ss_table.h"
#include "minilsm/block_cache.h"
#include "minilsm/memtable_iterator.h"
#include "minilsm/merging_iterator.h"
#include <memory>
#include <utility>
#include <charconv>
#include <unordered_map>
#include <unordered_set>
#include <cstdio>
#include<cstring>
#include<fstream>
#include<string>
#include<map>
#include<cstdint>
#include<vector>
#include<stdexcept>
#include<filesystem>
#include<algorithm>
#include<iostream>

enum class SyncMode{
    NONE,
    STANDARD,
    FULL
};

enum class CompactionMode { AUTOMATIC, MANUAL };

class MiniLSM{
    std::map<std::string, Entry> memtable_;
    std::string wal_path_;
    WritableFile wal_;
    BlockCache block_cache_;
    Manifest manifest_;
    std::unordered_map<uint64_t, SSTableReader> sstables_;
    uint64_t next_seq_ = 1;
    SyncMode sync_mode_;
    CompactionMode compaction_mode_;
    bool write_failed_ = false;
    static constexpr size_t FLUSH_THRESHOLD = 1000;

    void PublishManifest(Manifest next) {
        CheckWritable();
        try {
            next.Publish(sync_mode_ != SyncMode::NONE);
            manifest_ = std::move(next);
        } catch (...) {
            // A failed directory sync can leave the new name visible. Never roll back.
            write_failed_ = true;
            throw;
        }
    }

    static std::string TableName(uint64_t id) {
        return "sst_" + std::to_string(id) + ".db";
    }

    // Only canonical database names are eligible for cleanup.
    static bool ParseTableName(const std::string& name, uint64_t& id, bool& temporary) {
        if (name.rfind("sst_", 0) != 0) return false;
        const auto suffix = name.find('.', 4);
        if (suffix == std::string::npos || suffix == 4) return false;
        temporary = name.compare(suffix, std::string::npos, ".db.tmp") == 0;
        if (!temporary && name.compare(suffix, std::string::npos, ".db") != 0) return false;
        const char* end = name.data() + suffix;
        const auto result = std::from_chars(name.data() + 4, end, id);
        if (result.ptr != end) return false;
        if (result.ec != std::errc{}) throw std::overflow_error("SSTable ID out of range: " + name);
        return true;
    }

    void RecoverTables() {
        namespace fs = std::filesystem;
        if (fs::is_symlink(fs::symlink_status(wal_path_)) && !fs::exists(wal_path_)) {
            throw std::logic_error("Dangling WAL symlink");
        }
        const auto wal = fs::weakly_canonical(fs::absolute(wal_path_));
        const auto wal_name = wal.filename().string();
        uint64_t id;
        bool temporary;
        if (wal.parent_path() == fs::current_path() &&
            (wal_name == "MANIFEST" || wal_name == "MANIFEST.tmp" ||
             ParseTableName(wal_name, id, temporary))) {
            throw std::logic_error("WAL conflicts with reserved database name");
        }

        const bool has_wal = fs::exists(wal);
        bool has_manifest = false;
        std::vector<fs::path> temporary_files;
        std::unordered_map<uint64_t, fs::path> tables;
        for (const auto& entry : fs::directory_iterator(".")) {
            const auto name = entry.path().filename().string();
            const bool metadata = name == "MANIFEST" || name == "MANIFEST.tmp";
            if (!metadata && !ParseTableName(name, id, temporary)) continue;
            if (!fs::is_regular_file(entry.symlink_status())) {
                throw std::runtime_error("Invalid database file: " + name);
            }
            if (has_wal && fs::equivalent(entry.path(), wal)) {
                throw std::logic_error("WAL aliases a database file");
            }
            if (name == "MANIFEST") {
                has_manifest = true;
            } else if (metadata || temporary) {
                temporary_files.push_back(entry.path());
            } else if (!tables.emplace(id, entry.path()).second) {
                throw std::runtime_error("Duplicate SSTable ID");
            }
        }

        if (!has_manifest && !tables.empty()) {
            throw std::runtime_error("SSTables found without MANIFEST");
        }
        if (has_manifest) {
            manifest_ = Manifest::Load();
            if (manifest_.next_seq == 0) throw std::runtime_error("Invalid manifest sequence");
            for (const auto& level : manifest_.levels) {
                for (const auto& table : level) {
                    const auto table_id = table.sstable_id;
                    const auto name = TableName(table_id);
                    const auto found = tables.find(table_id);
                    if (found == tables.end() || found->second.filename() != name ||
                        fs::file_size(name) != table.table_size) {
                        throw std::runtime_error("Missing or mismatched SSTable: " + name);
                    }
                    if (manifest_.next_sst_id && table_id >= *manifest_.next_sst_id) {
                        throw std::runtime_error("Invalid next SSTable ID");
                    }
                    auto reader = sstables_.try_emplace(table_id, name, table_id, block_cache_).first;
                    if (reader->second.MaxSeq() >= manifest_.next_seq) {
                        throw std::runtime_error("Manifest sequence behind SSTable: " + name);
                    }
                    tables.erase(found);
                }
            }
            // A prior rename may have succeeded before its directory sync failed.
            if (sync_mode_ != SyncMode::NONE) WritableFile::SyncDir(".");
        }

        // No recovery files are removed until all live readers have been validated.
        for (const auto& path : temporary_files) fs::remove(path);
        if (!has_manifest) manifest_.Publish(sync_mode_ != SyncMode::NONE);
        for (const auto& [table_id, path] : tables) {
            if (path.filename() == TableName(table_id)) fs::remove(path);
        }
    }

    void CheckWritable() const{
        if(write_failed_){
            throw std::runtime_error("Database in failed state. Reopen");
        }
    }

    public:

    explicit MiniLSM(SyncMode mode = SyncMode::NONE,
                     std::size_t cache_bytes = BlockCache::DEFAULT_CAPACITY,
                     CompactionMode compaction_mode = CompactionMode::AUTOMATIC)
        : block_cache_(cache_bytes), sync_mode_(mode), compaction_mode_(compaction_mode) {}

    bool NeedsReopen() const noexcept { return write_failed_; }

    BlockCache::Stats CacheStats() const { return block_cache_.GetStats(); }

    void Put(const std::string& key, const std::string& val){
        CheckWritable();
        uint64_t seq = next_seq_++;
        try{
            WriteRecord(wal_, 1,seq, key, val);
            if(sync_mode_ == SyncMode::FULL){
                wal_.SyncFile();
            }
            memtable_[key] = {val, false, seq};
        }
        catch(...){
            write_failed_ = true;
            throw;
        }

        if(memtable_.size() >= FLUSH_THRESHOLD)
            Flush();
    }

    void Delete(const std::string& key){
        CheckWritable();
        uint64_t seq = next_seq_++;

        try{
            WriteRecord(wal_, 0, seq, key, "");
            if(sync_mode_ == SyncMode::FULL){
                wal_.SyncFile();
            }
            memtable_[key] = {"", true, seq};
        }
        catch(...){
            write_failed_ = true;
            throw;
        }

        if(memtable_.size() >= FLUSH_THRESHOLD)
            Flush();
    }

    void Open(const std::string& wal_path){
        if (wal_.IsOpen() || write_failed_) {
            throw std::logic_error("Open requires a fresh MiniLSM instance");
        }
        // A failed recovery must never leave a writable instance.
        write_failed_ = true;
        uint64_t max_seq = 0;
        wal_path_ = wal_path;
        RecoverTables();

        // Replay the WAL only after validating the published database state.
        std::ifstream in(wal_path_, std::ios::binary);

        uint8_t type;
        uint64_t seq = 0;
        std::string key;
        std::string val;

        std::uintmax_t last_valid_offset = 0;

        if (!in.is_open() && std::filesystem::exists(wal_path_)) {
            throw std::runtime_error("Cannot read existing WAL: " + wal_path_);
        }

        if(in.is_open()){

            while(ReadRecord(in, type, seq, key, val)){
                max_seq = std::max(max_seq, seq);

                if(type==1)
                    memtable_[key] = {val, false, seq};
                else if(type==0)
                    memtable_[key] = {"", true, seq};
                else 
                    break;
                
                auto pos = in.tellg(); //if ReadRecord fails, then tellg returns -1;
                if(pos >= 0){
                    last_valid_offset = static_cast<std::uintmax_t>(pos);
                }
            } 

            if (in.bad()) {
                throw std::runtime_error("WAL read failed: " + wal_path_);
            }
            in.close();

            if (last_valid_offset < std::filesystem::file_size(wal_path_)) { //if filepath is larger than last_valid_offset, it means that some corupt path is there so truncate it 
                std::filesystem::resize_file(wal_path_, last_valid_offset);
            }
        }

        wal_.OpenAppend(wal_path_);
        if (sync_mode_ == SyncMode::FULL) {
            const auto parent = std::filesystem::path(wal_path_).parent_path();
            WritableFile::SyncDir(parent.empty() ? "." : parent.string());
        }

        next_seq_ = std::max(manifest_.next_seq, max_seq + 1);
        write_failed_ = false;
    }

    bool Get(const std::string& key, std::string& val_out){
        //Scan in memtable_
        auto it = memtable_.find(key);
        if(it != memtable_.end()){
            if(it->second.is_deleted)   //found and deleted, so mark it as not found
                return false;
            else{
                val_out = it->second.value; //found and not deleted, so assign val_out;
                return true;
            }
        }

        if (manifest_.levels.empty()) return false;

        // L0 ranges may overlap. Search newest first.
        const auto& level0 = manifest_.levels.front();
        for (auto table = level0.rbegin(); table != level0.rend(); ++table) {
            if (key < table->min_key || key > table->max_key) continue;
            const auto result = sstables_.at(table->sstable_id).Get(key, val_out);
            if (result != LookupResult::NOT_FOUND) return result == LookupResult::FOUND;
        }

        // L1+ ranges are sorted and disjoint within each level.
        for (std::size_t i = 1; i < manifest_.levels.size(); ++i) {
            const auto& level = manifest_.levels[i];
            const auto table = std::lower_bound(
                level.begin(), level.end(), key,
                [](const SSTableMeta& meta, const std::string& target) {
                    return meta.max_key < target;
                });
            if (table == level.end() || key < table->min_key) continue;

            const auto result = sstables_.at(table->sstable_id).Get(key, val_out);
            if (result != LookupResult::NOT_FOUND) return result == LookupResult::FOUND;
        }
        return false;
    }

    std::vector<std::pair<std::string, std::string>>
Scan(const std::string& start,
     const std::string& end) {

    std::vector<std::pair<std::string, std::string>> result;

    if(start >= end) 
        return result;

    std::vector<std::unique_ptr<Iterator>> children;
    children.push_back(std::make_unique<MemTableIterator>(memtable_));
    auto add_table = [&](const SSTableMeta& table) {
        auto& reader = sstables_.at(table.sstable_id);
        children.push_back(std::make_unique<SSTableIterator>(reader));
    };

    if (!manifest_.levels.empty()) {
        const auto& l0 = manifest_.levels.front();
        for (auto table = l0.rbegin(); table != l0.rend(); ++table) {
            if (table->max_key >= start && table->min_key < end) add_table(*table);
        }
    }

    for (std::size_t i = 1; i < manifest_.levels.size(); ++i) {
        const auto& level = manifest_.levels[i];
        auto table = std::lower_bound(
            level.begin(), level.end(), start,
            [](const SSTableMeta& meta, const std::string& target) {
                return meta.max_key < target;
            });
        for (; table != level.end() && table->min_key < end; ++table) {
            add_table(*table);
        }
    }

    MergingIterator merged(std::move(children));
    merged.Seek(start);

    while(merged.Valid() && merged.Key() < end){
        std::string current_key(merged.Key());
        if(!merged.IsDeleted()){
            result.emplace_back(current_key, merged.Value());
        }
        merged.Next();
    
        while(merged.Valid() && current_key == merged.Key()){
            merged.Next();
        }
    }

    return result;
}

    // Compact the whole source level. The WAL and any unflushed mutations stay put.
    void CompactLevel(std::size_t source_level) {
        CheckWritable();
        const auto plan = BuildCompactionPlan(manifest_, source_level);
        if (plan.groups.empty()) return;

        Manifest next = manifest_;
        const auto destination = source_level + 1;
        if (destination == next.levels.size()) next.levels.emplace_back();
        auto& source = next.levels[source_level];
        auto& dest = next.levels[destination];

        std::unordered_set<uint64_t> obsolete;
        std::vector<SSTableMeta> outputs;
        std::vector<std::pair<uint64_t, std::string>> cleanup;
        try {
            for (const auto& group : plan.groups) {
                if (group.IsTrivialMove()) continue;
                auto merged = MergeCompactionGroup(manifest_, source_level, group, sstables_,
                                                   next.next_sst_id, sync_mode_ != SyncMode::NONE);
                next.next_sst_id = merged.next_sst_id;
                for (auto& table : merged.tables) outputs.push_back(std::move(table));
                obsolete.insert(group.source_ids.begin(), group.source_ids.end());
                obsolete.insert(group.destination_ids.begin(), group.destination_ids.end());
            }

            // Every source left out of a merge is a trivial move. Keep its ID and reader.
            dest.erase(std::remove_if(dest.begin(), dest.end(), [&](const SSTableMeta& table) {
                return obsolete.count(table.sstable_id) != 0;
            }), dest.end());
            for (auto& table : source) {
                if (!obsolete.count(table.sstable_id)) dest.push_back(std::move(table));
            }
            source.clear();

            // Readers must be usable before the new MANIFEST can become visible.
            for (auto& table : outputs) {
                const auto id = table.sstable_id;
                if (!sstables_.try_emplace(id, TableName(id), id, block_cache_).second) {
                    throw std::runtime_error("Duplicate compaction output ID");
                }
                dest.push_back(std::move(table));
            }
            std::sort(dest.begin(), dest.end(), [](const SSTableMeta& a, const SSTableMeta& b) {
                return a.min_key < b.min_key;
            });
            for (std::size_t i = 1; i < dest.size(); ++i) {
                if (dest[i - 1].max_key >= dest[i].min_key) {
                    throw std::logic_error("Overlapping compaction outputs");
                }
            }
            for (auto id : obsolete) cleanup.emplace_back(id, TableName(id));
            PublishManifest(std::move(next));
        } catch (...) {
            // Orphan outputs can occupy the next file ID. Reopen before writing again.
            // A rename may already have succeeded, so leave both file sets intact.
            write_failed_ = true;
            throw;
        }

        // Publication committed. A failed unlink can be retried during recovery.
        for (const auto& [id, name] : cleanup) {
            sstables_.erase(id);
            if (::unlink(name.c_str()) != 0 && errno != ENOENT) {
                std::fprintf(stderr, "MiniLSM: failed to remove %s (errno %d)\n", name.c_str(), errno);
            }
        }
    }

    void Flush(){
        CheckWritable();
        if(memtable_.empty())   return;

        try{
            if (!manifest_.next_sst_id) throw std::overflow_error("SSTable IDs exhausted");
            const uint64_t id = *manifest_.next_sst_id;
            const std::string sst_name = TableName(id);
            const std::string tmp_sst_name = sst_name + ".tmp";

            WritableFile sst;
            sst.OpenExclusive(tmp_sst_name);

            SSTableBuilder builder(sst, memtable_.size());
            for(const auto& [key, entry] : memtable_){
                builder.Add(key, entry.value, entry.seq_num, entry.is_deleted);
            }
            builder.Finish();

            if(sync_mode_ != SyncMode::NONE)
                sst.SyncFile();
            sst.Close();
            WritableFile::RenameNoReplace(tmp_sst_name, sst_name);
            if(sync_mode_ != SyncMode::NONE)
                WritableFile::SyncDir(".");

            if (!sstables_.try_emplace(id, sst_name, id, block_cache_).second) {
                throw std::runtime_error("Duplicate SSTable ID");
            }
            Manifest next = manifest_;
            if (next.levels.empty()) next.levels.emplace_back();
            next.levels.front().push_back({id, memtable_.begin()->first, memtable_.rbegin()->first,
                                           std::filesystem::file_size(sst_name)});
            next.next_seq = next_seq_;
            if (id == UINT64_MAX) next.next_sst_id.reset();
            else next.next_sst_id = id + 1;
            PublishManifest(std::move(next));

            wal_.Truncate();
            if(sync_mode_ != SyncMode::NONE)
                wal_.SyncFile();

            memtable_.clear();
        }
        catch(...){
            write_failed_ = true;
            throw;
        }

        // Flush has committed. Never make callers retry a successful mutation
        // because subsequent maintenance failed.
        if (compaction_mode_ == CompactionMode::AUTOMATIC) {
            try {
                if (auto level = PickCompactionLevel(manifest_)) CompactLevel(*level);
            } catch (const std::exception& error) {
                std::fprintf(stderr, "MiniLSM: flush committed, automatic compaction failed: %s%s\n",
                             error.what(), NeedsReopen() ? " (reopen before writing)" : "");
            } catch (...) {
                std::fprintf(stderr, "MiniLSM: flush committed, automatic compaction failed%s\n",
                             NeedsReopen() ? " (reopen before writing)" : "");
            }
        }
    }
};
