#pragma once

#include<crc32c/crc32c.h>
#include<cctype>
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

constexpr uint32_t MAX_KEY_SIZE = 64 * 1024 * 1024; //64MB 
constexpr uint32_t MAX_VAL_SIZE = 64 * 1024 * 1024;

struct Entry {
    std::string value;
    bool is_deleted = false; // Tombstone flag
    uint64_t seq_num = 0;
};

inline void WriteRecord(std::ofstream& out, uint8_t type, uint64_t seq_num, const std::string& key, const std::string& val){
    const uint32_t key_len = static_cast<uint32_t>(key.size());
    const uint32_t val_len = static_cast<uint32_t>(val.size());
    const size_t total_size = 21 + key_len + val_len; //4 byte crc, 1 byte type, 8 byte seq_num, 4 bytes each key_len and val_len;

    std::string buf;
    buf.reserve(total_size);
    buf.append(sizeof(uint32_t), '\0');
    buf.append(reinterpret_cast<const char*>(&type), sizeof(type));
    buf.append(reinterpret_cast<const char*>(&seq_num), sizeof(seq_num));
    buf.append(reinterpret_cast<const char*>(&key_len), sizeof(key_len));
    buf.append(reinterpret_cast<const char*>(&val_len), sizeof(val_len));
    buf.append(key);
    buf.append(val);

    uint32_t crc = crc32c::Crc32c(buf.data()+4, buf.size()-4);
    std::memcpy(buf.data(), &crc, sizeof(crc)); //fill the first 4 bytes of buffer with crc
    
    out.write(buf.data(), buf.size()); //write once


    //v0
    // out.write(reinterpret_cast<const char*>(&type), sizeof(type)); //write needs const char* so reinterpret_cast needed
    // out.write(reinterpret_cast<const char*>(&key_len), sizeof(key_len));
    // out.write(reinterpret_cast<const char*>(&val_len), sizeof(val_len));

    // out.write(key.data(), key_len); //data() fn returns const char* pointer
    // out.write(val.data(), val_len);
}

inline bool ReadRecord(std::ifstream& in, uint8_t& type,uint64_t& seq_num, std::string& key, std::string& val){
    uint32_t key_len = 0;
    uint32_t val_len = 0;
    uint32_t stored_crc=0;

    in.read(reinterpret_cast<char*>(&stored_crc), sizeof(stored_crc));
    in.read(reinterpret_cast<char*>(&type), sizeof(type));
    in.read(reinterpret_cast<char*>(&seq_num), sizeof(seq_num));
    in.read(reinterpret_cast<char*>(&key_len), sizeof(key_len));
    in.read(reinterpret_cast<char*>(&val_len), sizeof(val_len));

    if(!in) return false;

    if(key_len > MAX_KEY_SIZE || val_len > MAX_VAL_SIZE)    return false;

    key.resize(key_len); 
    val.resize(val_len);

    if(key_len > 0)
        in.read(key.data(), key_len);
    if(val_len > 0)
        in.read(val.data(), val_len);

    if(!in) return false;

    uint32_t computed_crc = 0;
    computed_crc = crc32c::Extend(computed_crc, reinterpret_cast<const uint8_t*>(&type), sizeof(type));
    computed_crc = crc32c::Extend(computed_crc, reinterpret_cast<const uint8_t*>(&seq_num), sizeof(seq_num));
    computed_crc = crc32c::Extend(computed_crc, reinterpret_cast<const uint8_t*>(&key_len), sizeof(key_len));
    computed_crc = crc32c::Extend(computed_crc, reinterpret_cast<const uint8_t*>(&val_len), sizeof(val_len));
    computed_crc = crc32c::Extend(computed_crc, reinterpret_cast<const uint8_t*>(key.data()), key.size());
    computed_crc = crc32c::Extend(computed_crc, reinterpret_cast<const uint8_t*>(val.data()), val.size());

    return computed_crc == stored_crc;
}

class MiniLSM{
    std::map<std::string, Entry> memtable_;
    std::string wal_path_;
    std::ofstream wal_;
    std::vector<std::string> sstables_;
    uint64_t next_seq_ = 1;
    static constexpr size_t FLUSH_THRESHOLD = 4;

    public:
    void Put(const std::string& key, const std::string& val){
        uint64_t seq = next_seq_++;
        WriteRecord(wal_, 1,seq, key, val);
        wal_.flush();

        memtable_[key] = {val, false, seq};
        
        if(memtable_.size() >= FLUSH_THRESHOLD) Flush();
    }

    void Delete(const std::string& key){
        uint64_t seq = next_seq_++;
        WriteRecord(wal_, 0, seq, key, "");
        wal_.flush();

        memtable_[key] = {"", true, seq};

        if(memtable_.size() >= FLUSH_THRESHOLD) Flush();
    }

    void Open(const std::string& wal_path){
        uint64_t max_seq = 0;
        //READ WAL
        wal_path_ = wal_path;
        std::ifstream in(wal_path_, std::ios::binary);

        uint8_t type;
        uint64_t seq = 0;
        std::string key;
        std::string val;

        std::uintmax_t last_valid_offset = 0;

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

            in.close();

            if (last_valid_offset < std::filesystem::file_size(wal_path_)) { //if filepath is larger than last_valid_offset, it means that some corupt path is there so truncate it 
                std::filesystem::resize_file(wal_path_, last_valid_offset);
            }
        }

        wal_.open(wal_path_, std::ios::binary | std::ios::app); //Create a new wal log file if not present;

        //READ SSTables sst_0.db, sst_1.db and push them in sstables_
        sstables_.clear();
        std::vector<std::pair<int, std::string>> discovered;

        for (const auto& entry : std::filesystem::directory_iterator(".")) {
            if (!entry.is_regular_file()) continue;

            std::string name = entry.path().filename().string();
            if (name.rfind("sst_", 0) == 0 && name.size() > 7 &&
                name.compare(name.size() - 3, 3, ".db") == 0) {
                std::string id_str = name.substr(4, name.size() - 7);
                bool all_digits = std::all_of(id_str.begin(), id_str.end(),
                                            [](unsigned char c) { return std::isdigit(c); });
                if (all_digits) {
                    discovered.emplace_back(std::stoi(id_str), name);
                }
            }
        }

        std::sort(discovered.begin(), discovered.end());
        for (auto& [id, name] : discovered) {
            sstables_.push_back(std::move(name));
        }
        
        //read the last sstable
        if(!sstables_.empty()){
            std::ifstream sstables_in(sstables_.back(), std::ios::binary);
            while(ReadRecord(sstables_in, type, seq, key, val)){
                max_seq = std::max(max_seq, seq);
            }
        }

        next_seq_ = max_seq + 1;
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
        for(int i=sstables_.size()-1;i>=0;i--){
            std::ifstream in(sstables_[i], std::ios::binary);
            
            uint8_t type;
            uint64_t record_seq = 0;
            std::string record_key, record_value;
            while(ReadRecord(in, type, record_seq, record_key, record_value)){
                if(record_key == key){
                    if(type==0) 
                        return false;
                    else{
                        val_out = record_value;
                        return true;
                    }
                }
                else if(record_key > key)
                    break;
            }
        }
        return false;
    }

    void Flush(){
        if(memtable_.empty())   return;

        const std::string sst_name = "sst_" + std::to_string(sstables_.size()) + ".db";
        std::ofstream sst(sst_name, std::ios::binary);

        for(const auto& [key, entry] : memtable_){
            WriteRecord(sst, entry.is_deleted ? 0 : 1, entry.seq_num, key, entry.value);
        }
        sst.flush();
        sst.close();
        if(!sst)     
            throw std::runtime_error("Failed to write SSTable: " + sst_name);

        sstables_.push_back(sst_name);
        memtable_.clear();
        
        wal_.close();
        wal_.open(wal_path_, std::ios::binary | std::ios::trunc);
    }
};