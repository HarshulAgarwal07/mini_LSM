#pragma once

#include<crc32c/crc32c.h>
#include "minilsm/record_codec.h"
#include "minilsm/iterator.h"
#include <cassert>
#include <string_view>
#include <cstring>
#include <utility>
#include <cstddef>
#include <string>
#include <cstdint>
#include <stdexcept>

class DataBlockBuilder {
private:
    static constexpr std::size_t BLOCK_SIZE = 4096;
    std::string buffer_;

public:
    void Add(const std::string& encoded_record){
        if(!CanFit(encoded_record.size()) || encoded_record.empty()){
            throw std::runtime_error("Record is empty or too big to fit in the current block");
        }
        buffer_ += encoded_record;
    }

    bool CanFit(std::size_t record_size) const{
        if(Empty())
            return true;
        return Size() <= BLOCK_SIZE &&
       record_size <= BLOCK_SIZE - Size();
    }

    std::size_t Size() const{
        return buffer_.size();
    }

    bool Empty() const{
        return buffer_.empty();
    }

    std::string Finish() const{
        if(buffer_.empty())
            throw std::runtime_error("Block is empty");

        uint32_t crc = crc32c::Crc32c(buffer_);
        std::string crc_buffer_ = buffer_;
        crc_buffer_.append(reinterpret_cast<const char*>(&crc), sizeof(crc));
        return crc_buffer_;
    }

    void Reset(){
        buffer_.clear();
    }
};


enum class LookupResult {
    FOUND,
    DELETED,
    NOT_FOUND
};

class DataBlockReader {
private:
    std::string data_;

public:
    explicit DataBlockReader(std::string block) {
        if(block.size() < 25) //21 + 4 for crc
            throw std::runtime_error("Payload smaller than minimum size");
        
        uint32_t stored_crc;
        std::memcpy(&stored_crc, block.data()+block.size()-4, sizeof(stored_crc));
        uint32_t crc = crc32c::Crc32c(block.data(), block.size()-4);
        if(crc != stored_crc)
            throw std::runtime_error("Checksum failed");
        
        block.resize(block.size() - 4);
        data_ = std::move(block);
    }

    std::size_t EncodedSize() const {
        return data_.size() + sizeof(uint32_t);
    }

    LookupResult Get(
        std::string_view target,
        std::string& value
    ) const {
        std::string_view remaining = data_;
        uint8_t type;
        uint64_t seq_num;
        std::string_view key, val;

        while(DecodeRecord(remaining, type, seq_num, key, val)){
            if(key == target){
                if(type == 0){
                    return LookupResult::DELETED;
                }else{
                    value.assign(val.data(), val.size());
                    return LookupResult::FOUND;
                }
            }else if(key > target){
                return LookupResult::NOT_FOUND;
            }
        }
        return LookupResult::NOT_FOUND;
    }

    std::string_view Payload() const{
        return data_;
    }
};

class DataBlockIterator final : public Iterator {
private:
    std::string_view payload_;
    std::string_view remaining_;

    std::string_view key_;
    std::string_view value_;

    uint64_t seq_num_ = 0;
    uint8_t type_ = 0;

    bool valid_ = false;

    void DecodeNext(){
        valid_ = false;
        valid_ = DecodeRecord(remaining_, type_, seq_num_, key_, value_);
    }

public:
    explicit DataBlockIterator(const DataBlockReader& reader):
    payload_(reader.Payload()), remaining_(payload_) {}

    DataBlockIterator(DataBlockReader&&) = delete;

    void Seek(const std::string& target) override{
        remaining_ = payload_;
        do{
            DecodeNext();
        }
        while(Valid() && key_ < target);
    }

    void Next() override{
        assert(Valid());
        DecodeNext();
    }

    bool Valid() const override{
        return valid_;
    }

    std::string_view Key() const override{
        assert(Valid());
        return key_;
    }

    std::string_view Value() const override{
        assert(Valid());
        return value_;
    }

    uint64_t SeqNum() const override{
        assert(Valid());
        return seq_num_;
    }

    bool IsDeleted() const override{
        assert(Valid());
        return type_ == 0;
    }
};