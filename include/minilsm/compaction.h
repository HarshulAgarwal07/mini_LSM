#pragma once

#include "minilsm/compaction_output.h"
#include "minilsm/manifest.h"
#include "minilsm/merging_iterator.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// Compare file count at L0 with byte usage at L1+ by normalizing each to its limit.
inline std::optional<std::size_t> PickCompactionLevel(const Manifest& manifest) {
    constexpr std::size_t L0_COMPACTION_THRESHOLD = 4;
    constexpr uint64_t L1_MAX_BYTES = 64ULL * 1024 * 1024;
    constexpr uint64_t LEVEL_SIZE_MULTIPLIER = 10;
    // The manifest format allows at most UINT32_MAX tables per level.
    constexpr long double MAX_LEVEL_BYTES = static_cast<long double>(UINT32_MAX) * UINT64_MAX;

    std::optional<std::size_t> best;
    long double best_score = 0;
    long double capacity = L1_MAX_BYTES;
    for (std::size_t i = 0; i < manifest.levels.size(); ++i) {
        const auto& level = manifest.levels[i];
        long double score;
        if (i == 0) {
            score = static_cast<long double>(level.size()) / L0_COMPACTION_THRESHOLD;
        } else {
            if (capacity > MAX_LEVEL_BYTES) break;
            long double bytes = 0;
            for (const auto& table : level) bytes += table.table_size;
            score = bytes / capacity;
            capacity *= LEVEL_SIZE_MULTIPLIER;
        }
        // Strict comparison preserves the shallower level on ties.
        if (score >= 1 && score > best_score) {
            best = i;
            best_score = score;
        }
    }
    return best;
}

// One connected group of overlapping ranges, identified by SSTable IDs.
struct CompactionGroup {
    std::vector<uint64_t> source_ids;
    std::vector<uint64_t> destination_ids;

    bool IsTrivialMove() const noexcept {
        return source_ids.size() == 1 && destination_ids.empty();
    }
};

// All groups target source_level + 1. Omit groups with no source tables.
struct CompactionPlan {
    std::size_t source_level = 0;
    std::vector<CompactionGroup> groups;
};

// Plan the entire source level. L1 and deeper levels are sorted and disjoint.
// Merge Intervals Leetcode algo
inline CompactionPlan BuildCompactionPlan(const Manifest& manifest, std::size_t source_level) {
    CompactionPlan plan{source_level, {}};
    const auto& levels = manifest.levels;
    if (source_level >= levels.size() || levels[source_level].empty()) return plan;

    // Sort pointers so the live L0 keeps its flush order and no keys are copied.
    std::vector<const SSTableMeta*> sources;
    sources.reserve(levels[source_level].size());
    for (const auto& table : levels[source_level]) sources.push_back(&table);
    if (source_level == 0) {
        std::sort(sources.begin(), sources.end(), [](const auto* a, const auto* b) {
            if (a->min_key != b->min_key) return a->min_key < b->min_key;
            return a->sstable_id < b->sstable_id;
        });
    }

    const std::vector<SSTableMeta> empty;
    const auto& dest = source_level + 1 < levels.size() ? levels[source_level + 1] : empty;
    std::size_t i = 0, j = 0;
    while (i < sources.size()) {
        const auto& first = *sources[i++];
        auto& group = plan.groups.emplace_back();
        group.source_ids.push_back(first.sstable_id);
        std::string_view max_key = first.max_key;

        // These destination tables cannot overlap this or any later source.
        while (j < dest.size() && dest[j].max_key < first.min_key) ++j;

        // Either side can extend the group and bring more tables into range.
        while (true) {
            if (i < sources.size() && sources[i]->min_key <= max_key) {
                const auto& table = *sources[i++];
                group.source_ids.push_back(table.sstable_id);
                if (table.max_key > max_key) max_key = table.max_key;
            } else if (j < dest.size() && dest[j].min_key <= max_key) {
                const auto& table = dest[j++];
                group.destination_ids.push_back(table.sstable_id);
                if (table.max_key > max_key) max_key = table.max_key;
            } else {
                break;
            }
        }
    }
    return plan;
}

// A deeper range match is enough to retain a tombstone.
inline bool MayExistBelow(const Manifest& manifest,
                          std::size_t destination_level,
                          std::string_view key) {
    const auto& levels = manifest.levels;
    if (destination_level >= levels.size()) return false;

    for (std::size_t i = destination_level + 1; i < levels.size(); ++i) {
        const auto& level = levels[i];
        const auto table = std::lower_bound(
            level.begin(), level.end(), key,
            [](const SSTableMeta& meta, std::string_view target) {
                return meta.max_key < target;
            });
        if (table != level.end() && table->min_key <= key) return true;
    }
    return false;
}

// Merge one planned group. Pass the previous group's next_sst_id when chaining
// outputs. The caller publishes all groups together after the plan succeeds.
inline CompactionOutput MergeCompactionGroup(
    const Manifest& manifest, std::size_t source_level, const CompactionGroup& group,
    std::unordered_map<uint64_t, SSTableReader>& readers,
    std::optional<uint64_t> next_sst_id, bool durable) {
    if (source_level >= manifest.levels.size() || group.source_ids.empty() ||
        group.IsTrivialMove()) {
        throw std::invalid_argument("Expected a non-trivial compaction group");
    }

    std::vector<std::unique_ptr<Iterator>> children;
    children.reserve(group.source_ids.size() + group.destination_ids.size());
    auto add_inputs = [&](const std::vector<uint64_t>& ids) {
        for (uint64_t id : ids) {
            children.push_back(std::make_unique<SSTableIterator>(readers.at(id)));
        }
    };
    add_inputs(group.source_ids);
    add_inputs(group.destination_ids);

    CompactionOutputWriter writer(next_sst_id, durable);
    MergingIterator merged(std::move(children));
    merged.Seek("");
    while (merged.Valid()) {
        // The highest sequence comes first. Own the key across block changes.
        const std::string key(merged.Key());
        const bool deleted = merged.IsDeleted();
        if (!deleted || MayExistBelow(manifest, source_level + 1, key)) {
            writer.Add(key, merged.Value(), merged.SeqNum(), deleted);
        }

        // Even a discarded tombstone suppresses every older version.
        do {
            merged.Next();
        } while (merged.Valid() && merged.Key() == key);
    }
    return writer.Finish();
}
