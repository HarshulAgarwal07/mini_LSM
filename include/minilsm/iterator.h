#pragma once

#include <cstdint>
#include <string>
#include <string_view>

class Iterator {
public:
    virtual ~Iterator() = default;

    virtual void Seek(const std::string& target) = 0;

    virtual void Next() = 0;

    virtual bool Valid() const = 0;

    virtual std::string_view Key() const = 0;

    virtual std::string_view Value() const = 0;

    virtual uint64_t SeqNum() const = 0;

    virtual bool IsDeleted() const = 0;
};