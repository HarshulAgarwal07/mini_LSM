#pragma once

#include "minilsm/entry.h"
#include "minilsm/iterator.h"

#include <map>
#include <string>
#include <cassert>
#include <string_view>
#include <cstdint>

class MemTableIterator final : public Iterator {
private:
    using Table = std::map<std::string, Entry>;

    const Table& table_;

    Table::const_iterator current_;

public:
    explicit MemTableIterator(const Table& table):
    table_(table), current_(table.end()) {}

    void Seek(const std::string& target) override{
        current_ = table_.lower_bound(target);
    }

    void Next() override{
        assert(Valid());
        ++current_;
    }

    bool Valid() const override{
        return current_ != table_.end();
    }

    std::string_view Key() const override{
        assert(Valid());
        return current_->first;
    }

    std::string_view Value() const override{
        assert(Valid());
        return current_->second.value;
    }

    uint64_t SeqNum() const override{
        assert(Valid());
        return current_->second.seq_num;
    }

    bool IsDeleted() const override{
        assert(Valid());
        return current_->second.is_deleted;
    }
};