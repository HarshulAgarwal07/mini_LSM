#pragma once

#include<crc32c/crc32c.h>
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
#include <optional>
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

class MiniLSM{
    std::map<std::string, Entry> memtable_;
    std::string wal_path_;
    WritableFile wal_;
    BlockCache block_cache_;
    std::vector<SSTableReader> sstables_;
    uint64_t next_seq_ = 1;
    SyncMode sync_mode_;
    bool write_failed_ = false;
    std::optional<uint64_t> next_sst_id_ = 0;  // Empty when IDs are exhausted.
    static constexpr size_t FLUSH_THRESHOLD = 1000;

    void AdvanceSstId(uint64_t id) {
        if (id == UINT64_MAX) {
            next_sst_id_.reset();
        } else {
            next_sst_id_ = id + 1;
        }
    }

    void CheckWritable() const{
        if(write_failed_){
            throw std::runtime_error("Database in failed state. Reopen");
        }
    }

    public:

    explicit MiniLSM(SyncMode mode = SyncMode::NONE,
                     std::size_t cache_bytes = BlockCache::DEFAULT_CAPACITY)
        : block_cache_(cache_bytes), sync_mode_(mode) {}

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
        //READ WAL
        wal_path_ = wal_path;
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

        namespace fs = std::filesystem;
        std::vector<std::pair<uint64_t, std::string>> discovered;
        std::vector<fs::path> abandoned;
        for (const auto& entry : fs::directory_iterator(".")) {
            const std::string name = entry.path().filename().string();
            if (name.rfind("sst_", 0) != 0 || !fs::is_regular_file(entry.symlink_status())) {
                continue;
            }

            const auto suffix = name.find('.', 4);
            if (suffix == std::string::npos || suffix == 4) continue;
            const bool temporary = name.compare(suffix, std::string::npos, ".db.tmp") == 0;
            if (!temporary && name.compare(suffix, std::string::npos, ".db") != 0) continue;

            uint64_t id = 0;
            const char* end = name.data() + suffix;
            const auto result = std::from_chars(name.data() + 4, end, id);
            if (result.ptr != end) continue;
            if (result.ec != std::errc{}) {
                throw std::overflow_error("SSTable ID out of range: " + name);
            }
            if (fs::equivalent(entry.path(), wal_path_)) {
                throw std::logic_error("WAL conflicts with reserved SSTable name: " + name);
            }
            if (temporary) {
                abandoned.push_back(entry.path());
            } else {
                discovered.emplace_back(id, name);
            }
        }

        // The database directory has a single owner. Never publish partial files.
        for (const auto& path : abandoned) fs::remove(path);

        std::sort(discovered.begin(), discovered.end());
        if (!discovered.empty()) AdvanceSstId(discovered.back().first);
        std::optional<uint64_t> previous_id;
        for (const auto& [id, name] : discovered) {
            // Different filenames such as sst_1.db and sst_01.db can parse to one ID.
            if (previous_id == id) throw std::runtime_error("Duplicate SSTable ID");
            previous_id = id;
            sstables_.emplace_back(name, id, block_cache_);
            max_seq = std::max(max_seq, sstables_.back().MaxSeq());
        }

        next_seq_ = max_seq + 1;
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

        //Scan in SSTables
        for(auto it = sstables_.rbegin(); it!=sstables_.rend(); it++){
            auto result = it->Get(key, val_out);
            if(result == LookupResult::FOUND)
                return true;
            else if(result == LookupResult::DELETED)
                return false;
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
    children.reserve(sstables_.size() + 1);

    children.push_back(std::make_unique<MemTableIterator>(memtable_));
    for(auto it = sstables_.rbegin(); it != sstables_.rend(); it++){
        children.push_back(std::make_unique<SSTableIterator>(*it));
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

    void Flush(){
        CheckWritable();
        if(memtable_.empty())   return;

        try{
            if (!next_sst_id_) throw std::overflow_error("SSTable IDs exhausted");
            const uint64_t id = *next_sst_id_;
            const std::string sst_name = "sst_" + std::to_string(id) + ".db";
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

            // Validate the new table metadata before discarding the WAL.
            sstables_.emplace_back(sst_name, id, block_cache_);
            wal_.Truncate();
            if(sync_mode_ != SyncMode::NONE)
                wal_.SyncFile();

            AdvanceSstId(id);
            memtable_.clear();
        }
        catch(...){
            write_failed_ = true;
            throw;
        }
    }
};
