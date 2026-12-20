#pragma once

#include <cstdint>
#include <string>

struct Entry {
    std::string value;
    bool is_deleted = false;
    uint64_t seq_num = 0;
};
