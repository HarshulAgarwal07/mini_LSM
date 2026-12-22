#pragma once

#include "minilsm/writable_file.h"

#include <crc32c/crc32c.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>

constexpr std::size_t RECORD_HEADER_SIZE = 21;
constexpr uint32_t MAX_KEY_SIZE = 64 * 1024 * 1024; //64MB
constexpr uint32_t MAX_VAL_SIZE = 64 * 1024 * 1024;

inline std::string EncodeRecord( uint8_t type,
    uint64_t seq_num,
    const std::string& key,
    const std::string& val){

    const uint32_t key_len = static_cast<uint32_t>(key.size());
    const uint32_t val_len = static_cast<uint32_t>(val.size());
    const size_t total_size = RECORD_HEADER_SIZE + key_len + val_len; //4 byte crc, 1 byte type, 8 byte seq_num, 4 bytes each key_len and val_len;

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

    return buf;
}
inline void WriteRecord(WritableFile& out, uint8_t type, uint64_t seq_num, const std::string& key, const std::string& val){
    std::string buf = EncodeRecord(type, seq_num, key, val);
    out.WriteAll(buf.data(), buf.size()); //write once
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

// Returned views borrow the block storage. Advance only after validation.
inline bool DecodeRecord(
    std::string_view& data,
    uint8_t& type,
    uint64_t& seq_num,
    std::string_view& key,
    std::string_view& val
) {
    if (data.empty()) return false;

    constexpr std::size_t HEADER_SIZE = RECORD_HEADER_SIZE;
    if (data.size() < HEADER_SIZE) {
        throw std::runtime_error("Truncated record header");
    }

    // Packed fields may be unaligned. Match EncodeRecord's native byte order.
    const char* base = data.data();
    uint32_t stored_crc, key_len, val_len;
    uint64_t seq;
    std::memcpy(&stored_crc, base, sizeof(stored_crc));
    const auto record_type = static_cast<uint8_t>(base[4]);
    std::memcpy(&seq, base + 5, sizeof(seq));
    std::memcpy(&key_len, base + 13, sizeof(key_len));
    std::memcpy(&val_len, base + 17, sizeof(val_len));

    if (record_type > 1 || (record_type == 0 && val_len != 0)) {
        throw std::runtime_error("Invalid record type or tombstone payload");
    }
    if (key_len > MAX_KEY_SIZE || val_len > MAX_VAL_SIZE) {
        throw std::runtime_error("Record length exceeds limit");
    }
    const std::size_t record_size = HEADER_SIZE + key_len + val_len;
    if (record_size > data.size()) {
        throw std::runtime_error("Truncated record payload");
    }

    const auto crc = crc32c::Crc32c(base + sizeof(stored_crc), record_size - sizeof(stored_crc));
    if (crc != stored_crc) {
        throw std::runtime_error("Record checksum mismatch");
    }

    type = record_type;
    seq_num = seq;
    key = data.substr(HEADER_SIZE, key_len);
    val = data.substr(HEADER_SIZE + key_len, val_len);
    data.remove_prefix(record_size);
    return true;
}
