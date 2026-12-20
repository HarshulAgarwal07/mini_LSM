#pragma once

#include "minilsm/iterator.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <queue>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class MergingIterator final : public Iterator {
private:
    struct HeapEntry {
        Iterator* iter;
        std::size_t source_id;
    };

    struct Compare {
        bool operator()(const HeapEntry& a,
                        const HeapEntry& b) const {
            const int order = a.iter->Key().compare(b.iter->Key());
            if (order != 0) return order > 0;

            const auto seq_a = a.iter->SeqNum();
            const auto seq_b = b.iter->SeqNum();
            if (seq_a != seq_b) return seq_a < seq_b;

            return a.source_id > b.source_id;
        }
    };

    using Heap = std::priority_queue<
        HeapEntry,
        std::vector<HeapEntry>,
        Compare
    >;

    std::vector<std::unique_ptr<Iterator>> children_;

    Heap heap_;

public:
    explicit MergingIterator(
        std::vector<std::unique_ptr<Iterator>> children
    ): children_(std::move(children)){}

    void Seek(const std::string& target) override{
        try{
            heap_ = Heap{};
            for (std::size_t i = 0; i < children_.size(); ++i) {
                auto& child = children_[i];
                child->Seek(target);
                if (child->Valid()) {
                    heap_.push({child.get(), i});
                }
            }
        }
        catch(...){
            heap_ = Heap{};
            throw;
        }
    }

    void Next() override{
        try{
            assert(Valid());
            auto curr = heap_.top(); 
            heap_.pop();

            curr.iter->Next();
            if(curr.iter->Valid()){
                heap_.push(curr);
            }
        }
        catch(...){
            heap_ = Heap{};
            throw;
        }
    }

    bool Valid() const override{
        return !heap_.empty();
    }

    std::string_view Key() const override{
        assert(Valid());
        return heap_.top().iter->Key();
    }

    std::string_view Value() const override{
        assert(Valid());
        return heap_.top().iter->Value();
    }

    uint64_t SeqNum() const override{
        assert(Valid());
        return heap_.top().iter->SeqNum();
    }

    bool IsDeleted() const override{
        assert(Valid());
        return heap_.top().iter->IsDeleted();
    }
};