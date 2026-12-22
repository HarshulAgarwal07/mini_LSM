#include "minilsm/manifest.h"

#include <cassert>
#include <cstring>
#include <iostream>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sys/stat.h>

#ifdef __linux__
static int fail_sync;
static int sync_count;

extern "C" int __real_fsync(int);
extern "C" int __wrap_fsync(int fd) {
    struct stat info{};
    assert(::fstat(fd, &info) == 0);
    ++sync_count;
    assert(sync_count == 1 ? S_ISREG(info.st_mode) : S_ISDIR(info.st_mode));
    if (sync_count == fail_sync) {
        errno = EIO;
        return -1;
    }
    return __real_fsync(fd);
}

static void TestPublication() {
    namespace fs = std::filesystem;
    const auto original = fs::current_path();
    char path[] = "manifest-test-XXXXXX";
    assert(::mkdtemp(path));
    fs::current_path(path);
    auto read_seq = [] {
        std::ifstream file("MANIFEST", std::ios::binary);
        assert(file);
        return Manifest::Decode(std::string(std::istreambuf_iterator<char>(file), {})).next_seq;
    };

    Manifest m;
    m.Publish(true);
    assert(sync_count == 2 && read_seq() == 1);
    m.next_seq = 2;
    for (int step : {1, 2}) {
        sync_count = 0;
        fail_sync = step;
        try {
            m.Publish(true);
            assert(false && "Expected publication to fail");
        } catch (const std::system_error& e) {
            assert(e.code().value() == EIO);
        }
        // File sync fails before rename. Directory sync fails after rename.
        assert(read_seq() == (step == 1 ? 1u : 2u));
        assert(!fs::exists("MANIFEST.tmp"));
    }

    sync_count = fail_sync = 0;
    m.next_seq = 3;
    m.Publish(false);
    assert(sync_count == 0 && read_seq() == 3);
    fs::remove("MANIFEST");
    fs::current_path(original);
    fs::remove(path);
    std::cout << "[PASS] Manifest publication and injected file/directory sync failures\n";
}
#endif

static void Reject(std::string_view bytes) {
    try {
        Manifest::Decode(bytes);
    } catch (const std::runtime_error&) {
        return;
    }
    assert(false && "Accepted invalid manifest");
}

static std::string WithChecksum(std::string payload) {
    const auto crc = crc32c::Crc32c(payload);
    payload.append(reinterpret_cast<const char*>(&crc), sizeof(crc));
    return payload;
}

int main() {
#ifdef __linux__
    TestPublication();
#endif
    Manifest m;
    assert(m.Encode().size() == 37);
    assert(Manifest::Decode(m.Encode()).next_sst_id == 0);
    m.next_sst_id.reset();
    assert(m.Encode().size() == 29);
    assert(!Manifest::Decode(m.Encode()).next_sst_id);

    m.next_seq = 123;
    m.next_sst_id = UINT64_MAX;
    m.levels = {
        {{5, "", "z", 100}, {6, "b", "x", 200}},
        {},
        {{1, "", "", 300}, {2, std::string("a\0b", 3), "z", 400}}
    };
    const auto bytes = m.Encode();
    const auto decoded = Manifest::Decode(bytes);
    assert(decoded.next_sst_id == UINT64_MAX && decoded.next_seq == 123);
    assert(decoded.levels.size() == 3 && decoded.levels[1].empty());
    assert(decoded.levels[2][1].min_key == std::string("a\0b", 3));
    assert(decoded.Encode() == bytes);
    std::cout << "[PASS] Manifest counters, binary keys, empty levels and L0 overlap\n";

    auto payload = bytes.substr(0, bytes.size() - sizeof(uint32_t));
    for (std::size_t i = 0; i < payload.size(); ++i) {
        Reject(WithChecksum(payload.substr(0, i)));
    }
    Reject("");
    Reject(WithChecksum(payload + "extra"));
    auto corrupt = bytes;
    corrupt.back() ^= 1;
    Reject(corrupt);

    // v1 offsets with a present next ID. Recompute the CRC to reach field validation.
    auto reject_field = [&](std::size_t offset, auto value) {
        auto changed = payload;
        std::memcpy(changed.data() + offset, &value, sizeof(value));
        Reject(WithChecksum(changed));
    };
    reject_field(0, uint64_t{0});
    reject_field(8, uint32_t{2});
    reject_field(20, uint8_t{7});
    reject_field(29, UINT32_MAX); // Level count
    reject_field(33, UINT32_MAX); // L0 table count
    reject_field(45, UINT32_MAX); // Min key length
    reject_field(49, uint32_t{500}); // Max key extends past input
    std::cout << "[PASS] Manifest checksum, truncation, header and bounds\n";

    auto invalid = m;
    invalid.levels[2][0].sstable_id = 5;
    Reject(invalid.Encode());
    invalid = m;
    invalid.levels[0][0].min_key = "zz";
    Reject(invalid.Encode());
    invalid = m;
    invalid.levels[2][0].max_key = invalid.levels[2][1].min_key;
    Reject(invalid.Encode());
    invalid.levels[2][0].max_key = "f";
    Reject(invalid.Encode());
    invalid = m;
    std::swap(invalid.levels[2][0], invalid.levels[2][1]);
    Reject(invalid.Encode());
    std::cout << "[PASS] Manifest duplicate IDs and invalid ranges\n";
}
