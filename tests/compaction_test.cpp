#include "minilsm/compaction.h"

#include "minilsm/compaction_output.h"

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

using IDs = std::vector<uint64_t>;

static void TestOutput() {
    namespace fs = std::filesystem;
    const auto original = fs::current_path();
    char path[] = "compaction-XXXXXX";
    assert(::mkdtemp(path));
    fs::current_path(path);

    auto empty = CompactionOutputWriter(std::nullopt, true).Finish();
    assert(empty.tables.empty() && !empty.next_sst_id && fs::is_empty("."));

    // Two records fit exactly. The next table is short, followed by a
    // dedicated oversized record and a final partial table.
    CompactionOutputWriter writer(7, true, 46);
    std::string borrowed = "ab";
    writer.Add("", borrowed, 5, false);
    borrowed.assign("xx");
    writer.Add("A", "x", 6, false);
    writer.Add("B", "ignored", 7, true);
    writer.Add("C", std::string(5000, 'v'), 8, false);
    writer.Add("D", "tail", 9, false);
    const auto output = writer.Finish();
    assert(output.tables.size() == 4 && output.next_sst_id == 11);
    assert(output.tables[0].min_key.empty() && output.tables[0].max_key == "A");
    for (std::size_t i = 0; i < output.tables.size(); ++i) {
        const auto& meta = output.tables[i];
        assert(meta.sstable_id == 7 + i);
        const std::string name = "sst_" + std::to_string(meta.sstable_id) + ".db";
        assert(meta.table_size == fs::file_size(name) && !fs::exists(name + ".tmp"));
        SSTableReader reader(name);
        assert(reader.MaxSeq() == 6 + i);
        std::string value;
        if (i == 0) {
            assert(reader.Get("", value) == LookupResult::FOUND && value == "ab");
            assert(reader.Get("A", value) == LookupResult::FOUND && value == "x");
        } else if (i == 1) {
            assert(reader.Get("B", value) == LookupResult::DELETED);
        } else if (i == 2) {
            assert(reader.Get("C", value) == LookupResult::FOUND && value == std::string(5000, 'v'));
        } else {
            assert(reader.Get("D", value) == LookupResult::FOUND && value == "tail");
        }
    }
    assert(!fs::exists("MANIFEST"));

    CompactionOutputWriter last(UINT64_MAX, false);
    last.Add("a", "", 10, false);
    assert(!last.Finish().next_sst_id);
    CompactionOutputWriter duplicate(20, false, 1);
    duplicate.Add("a", "", 11, false);
    try {
        duplicate.Add("a", "", 12, false);
        assert(false);
    } catch (const std::invalid_argument&) {}

    CompactionOutputWriter collision(7, false);
    collision.Add("X", "", 12, false);
    try {
        collision.Finish();
        assert(false);
    } catch (const std::system_error& e) {
        assert(e.code().value() == EEXIST);
    }
    assert(SSTableReader("sst_7.db").MaxSeq() == 6);
    try {
        collision.Finish();
        assert(false);
    } catch (const std::logic_error&) {}
    fs::current_path(original);
    fs::remove_all(path);
    std::cout << "[PASS] Byte splits, oversized records, tombstones and output failure\n";
}

static void TestMerge() {
    namespace fs = std::filesystem;
    const auto original = fs::current_path();
    char path[] = "merge-XXXXXX";
    assert(::mkdtemp(path));
    fs::current_path(path);

    Manifest m;
    m.levels.resize(3);
    std::unordered_map<uint64_t, SSTableReader> readers;
    auto input = [&](std::size_t level, CompactionOutputWriter& writer) {
        auto output = writer.Finish();
        const auto& table = output.tables.at(0);
        m.levels[level].push_back(table);
        readers.try_emplace(table.sstable_id, "sst_" + std::to_string(table.sstable_id) + ".db");
    };

    CompactionOutputWriter deep(1, false);
    deep.Add("B", "buried", 1, false);
    input(2, deep);
    CompactionOutputWriter old(2, false);
    old.Add("", "old", 2, false);
    old.Add("B", "old", 3, false);
    old.Add("D", "old", 4, false);
    input(1, old);
    CompactionOutputWriter first(3, false);
    first.Add("", "middle", 5, false);
    first.Add("C", "", 6, true);
    input(0, first);
    CompactionOutputWriter latest(4, false);
    latest.Add("", std::string(5000, 'x'), 7, false);
    latest.Add("B", "", 8, true);
    latest.Add("C", "new", 9, false);
    latest.Add("D", "", 10, true);
    input(0, latest);

    // An independent group can eliminate every version, even with no IDs left.
    CompactionOutputWriter gone(5, false);
    gone.Add("Z", "obsolete", 11, false);
    input(0, gone);
    CompactionOutputWriter deletion(6, false);
    deletion.Add("Z", "", 12, true);
    input(0, deletion);
    m.next_seq = 13;
    m.next_sst_id = UINT64_MAX;
    auto plan = BuildCompactionPlan(m, 0);
    assert(plan.groups.size() == 2);
    auto result = MergeCompactionGroup(m, 0, plan.groups[0], readers, m.next_sst_id, true);
    assert(result.tables.size() == 1 && !result.next_sst_id);
    assert(result.tables[0].min_key.empty() && result.tables[0].max_key == "C");
    {
        SSTableReader reader("sst_" + std::to_string(UINT64_MAX) + ".db");
        SSTableIterator it(reader);
        it.Seek("");
        assert(it.Valid() && it.Key().empty() && it.SeqNum() == 7 && !it.IsDeleted());
        assert(it.Value() == std::string(5000, 'x'));
        it.Next();
        assert(it.Valid() && it.Key() == "B" && it.SeqNum() == 8 && it.IsDeleted());
        it.Next();
        assert(it.Valid() && it.Key() == "C" && it.SeqNum() == 9 && !it.IsDeleted());
        assert(it.Value() == "new");
        it.Next();
        assert(!it.Valid());
    }
    auto empty = MergeCompactionGroup(m, 0, plan.groups[1], readers, result.next_sst_id, true);
    assert(empty.tables.empty() && !empty.next_sst_id);
    assert(!fs::exists("MANIFEST") && readers.size() == 6);
    readers.clear();
    fs::current_path(original);
    fs::remove_all(path);
    std::cout << "[PASS] Group merge preserves winners, masks deeper values and permits empty output\n";
}

static void TestScheduling() {
    constexpr uint64_t mib = 1024 * 1024;
    Manifest m;
    assert(!PickCompactionLevel(m));
    m.levels.resize(4);
    m.levels[0].resize(3);
    m.levels[1] = {{4, "a", "c", 32 * mib}, {5, "d", "k", 32 * mib - 1}};
    m.levels[2] = {{6, "a", "z", 640 * mib - 1}};
    assert(!PickCompactionLevel(m));
    ++m.levels[2][0].table_size;
    assert(PickCompactionLevel(m) == 2);
    ++m.levels[1][1].table_size;
    assert(PickCompactionLevel(m) == 1);
    m.levels[0].resize(4);
    assert(PickCompactionLevel(m) == 0);
    m.levels[1][1].table_size = 88 * mib;
    m.levels[2][0].table_size = 700 * mib;
    assert(PickCompactionLevel(m) == 1);
    m.levels[3] = {{7, "a", "z", 12800 * mib}};
    assert(PickCompactionLevel(m) == 3);
    m.levels.clear();
    m.levels.resize(1000);
    m.levels.back() = {{8, "a", "z", UINT64_MAX}};
    assert(!PickCompactionLevel(m));
    m.levels[1] = {{9, "a", "c", UINT64_MAX}, {10, "d", "f", 1}};
    assert(PickCompactionLevel(m) == 1);
    std::cout << "[PASS] Compaction scores, ties, level growth and overflow\n";
}

int main() {
    TestScheduling();
    TestOutput();
    TestMerge();
    Manifest m;
    assert(BuildCompactionPlan(m, 0).groups.empty());
    m.levels = {{}, {{1, "C", "I", 100}}};
    assert(BuildCompactionPlan(m, 0).groups.empty());
    assert(BuildCompactionPlan(m, 2).groups.empty());

    // A missing destination level is empty. Touching endpoints count as overlap.
    m.levels = {{{4, "X", "Z", 100}, {5, "D", "H", 100}, {6, "A", "D", 100},
                 {7, "B", "B", 100}, {8, "K", "K", 100}}};
    auto plan = BuildCompactionPlan(m, 0);
    assert(plan.source_level == 0 && plan.groups.size() == 3);
    assert(plan.groups[0].source_ids == IDs({6, 7, 5}));
    assert(plan.groups[0].destination_ids.empty() && !plan.groups[0].IsTrivialMove());
    assert(plan.groups[1].source_ids == IDs{8} && plan.groups[1].IsTrivialMove());
    assert(plan.groups[2].source_ids == IDs{4} && plan.groups[2].IsTrivialMove());
    std::cout << "[PASS] Overlapping L0 inputs merge, isolated inputs move\n";

    // C-I connects A-D to H-K. M-R stays untouched between groups.
    m.levels = {{{10, "X", "Z", 100}, {11, "H", "K", 100}, {12, "A", "D", 100}},
                {{1, "C", "I", 100}, {2, "M", "R", 100}}};
    const auto before = m.Encode();
    plan = BuildCompactionPlan(m, 0);
    assert(m.Encode() == before);
    assert(plan.groups.size() == 2);
    assert(plan.groups[0].source_ids == IDs({12, 11}));
    assert(plan.groups[0].destination_ids == IDs{1});
    assert(plan.groups[1].source_ids == IDs{10} && plan.groups[1].IsTrivialMove());
    std::cout << "[PASS] Destination bridge, untouched gap and original flush order\n";

    // A destination can begin before the first source and extend into the next.
    m.levels = {{}, {{5, "B", "E", 100}, {6, "H", "K", 100}, {7, "Y", "Z", 100}},
                {{1, "A", "B", 100}, {2, "E", "H", 100}, {3, "J", "M", 100},
                 {4, "Z", "Z", 100}}};
    plan = BuildCompactionPlan(m, 1);
    assert(plan.source_level == 1 && plan.groups.size() == 2);
    assert(plan.groups[0].source_ids == IDs({5, 6}));
    assert(plan.groups[0].destination_ids == IDs({1, 2, 3}));
    assert(plan.groups[1].source_ids == IDs{7});
    assert(plan.groups[1].destination_ids == IDs{4} && !plan.groups[1].IsTrivialMove());
    std::cout << "[PASS] L1 to L2 transitive overlaps and inclusive endpoints\n";

    assert(!MayExistBelow(Manifest{}, 0, "A"));
    m.levels = {{}, {{1, "A", "Z", 100}},
                {{2, "B", "F", 100}, {3, "K", "M", 100}}, {},
                {{4, "", "", 100}, {5, "H", "H", 100}}};
    assert(!MayExistBelow(m, 1, "A")); // Ignore the destination itself.
    assert(MayExistBelow(m, 1, "B"));
    assert(MayExistBelow(m, 1, "D"));
    assert(MayExistBelow(m, 1, "M"));
    assert(!MayExistBelow(m, 1, "G"));
    assert(!MayExistBelow(m, 1, "Z"));
    assert(MayExistBelow(m, 1, "H")); // Gap in L2, empty L3, match in L4.
    assert(MayExistBelow(m, 2, ""));
    assert(!MayExistBelow(m, 4, "H"));
    assert(!MayExistBelow(m, 5, "H"));
    std::cout << "[PASS] Tombstone retention checks only deeper inclusive ranges\n";
}
