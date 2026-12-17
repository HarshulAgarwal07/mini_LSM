#pragma once

#include <cstddef>
#include <memory>
#include <utility>
#include <vector>
#include <stdexcept>
#include <cstdint>


class Arena {
private:
    static constexpr std::size_t BLOCK_SIZE = 4096;

    std::vector<std::unique_ptr<char[]>> blocks_;

    char* alloc_ptr_ = nullptr;
    std::size_t remaining_ = 0;
    std::size_t allocated_bytes_ = 0;
    std::size_t used_bytes_ = 0;

    void AllocateNewBlock() {
        auto block = std::make_unique<char[]>(BLOCK_SIZE);
        blocks_.push_back(std::move(block));
        alloc_ptr_ = blocks_.back().get();
        remaining_ = BLOCK_SIZE;
        allocated_bytes_ += BLOCK_SIZE;
    }

    char* AllocateLargeBlock(std::size_t bytes){
        auto block = std::make_unique<char[]>(bytes);
        blocks_.push_back(std::move(block));
        allocated_bytes_ += bytes;
        used_bytes_ += bytes;
        return blocks_.back().get();
    }

public:
    Arena() = default;
    ~Arena() = default;

    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;

    Arena(Arena&&) = delete;
    Arena& operator=(Arena&&) = delete;

    char* Allocate(std::size_t bytes) {
        if(bytes==0)
            throw std::invalid_argument("Allocation size must be greater than 0 bytes");
        if(bytes > BLOCK_SIZE){
            return AllocateLargeBlock(bytes);
        }
        if(bytes > remaining_)
            AllocateNewBlock();
        
        char* stored_ptr = alloc_ptr_;
        alloc_ptr_ += bytes;
        remaining_ -= bytes;
        used_bytes_ += bytes;
        return stored_ptr;
    }

    char* AllocateAligned(std::size_t bytes, std::size_t alignment){
        // 1. Validate alignment
        if (alignment == 0 ||
            (alignment & (alignment - 1)) != 0 ||
            alignment > alignof(std::max_align_t)) {
            throw std::invalid_argument("Invalid alignment");
        }

        if (bytes==0) {
            throw std::invalid_argument("Allocation size must be greater than 0 bytes");
        }
        if(bytes > BLOCK_SIZE){
           return AllocateLargeBlock(bytes);
        }
        // Ensure a block exists
        if (alloc_ptr_ == nullptr) {
            AllocateNewBlock();
        }

        // 2. Calculate padding
        auto address = reinterpret_cast<std::uintptr_t>(alloc_ptr_);
        std::size_t padding = (alignment - address % alignment) % alignment;

        // 3. Check available space
        if (padding > remaining_ || bytes > remaining_ - padding) {
            // 4. Allocate a new block and recalculate padding
            AllocateNewBlock();

            address = reinterpret_cast<std::uintptr_t>(alloc_ptr_);
            padding = (alignment - address % alignment) % alignment;
        }

        if (padding > remaining_ || bytes > remaining_ - padding) {
            throw std::bad_alloc();
        }

        // 5. Return aligned address and update members
        char* result = alloc_ptr_ + padding;

        alloc_ptr_ += padding + bytes;
        remaining_ -= padding + bytes;
        used_bytes_ += padding + bytes;
        return result;
    }

    std::size_t AllocatedBytes() const noexcept{
        return allocated_bytes_;
    }
    std::size_t UsedBytes() const noexcept{
        return used_bytes_;
    }
    void Reset() noexcept{
        blocks_.clear();
        alloc_ptr_ = nullptr;
        remaining_ = 0;
        allocated_bytes_ = 0;
        used_bytes_ = 0;
    }
};