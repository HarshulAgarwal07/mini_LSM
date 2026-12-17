#include "minilsm/writable_file.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <cstdlib>
#include <type_traits>
#include <utility>

// GNU ld --wrap affects calls from this test executable only.
static int sync_error, truncate_error, seek_error, write_error;
static bool short_write, stall;

extern "C" {
int __real_fsync(int);
int __real_ftruncate(int, off_t);
off_t __real_lseek(int, off_t, int);
ssize_t __real_write(int, const void*, size_t);

int __wrap_fsync(int fd) {
    if (!sync_error) return __real_fsync(fd);
    errno = std::exchange(sync_error, 0);
    return -1;
}

int __wrap_ftruncate(int fd, off_t size) {
    if (!truncate_error) return __real_ftruncate(fd, size);
    errno = std::exchange(truncate_error, 0);
    return -1;
}

off_t __wrap_lseek(int fd, off_t offset, int origin) {
    if (!seek_error) return __real_lseek(fd, offset, origin);
    errno = std::exchange(seek_error, 0);
    return -1;
}

ssize_t __wrap_write(int fd, const void* data, size_t size) {
    if (write_error) {
        errno = std::exchange(write_error, 0);
        return -1;
    }
    if (std::exchange(stall, false)) return 0;
    if (std::exchange(short_write, false) && size > 2) size = 2;
    return __real_write(fd, data, size);
}
}

template<typename Error, typename Action>
void Expect(Action action, int code = 0) {
    try {
        action();
        assert(false && "Expected exception");
    } catch (const Error& e) {
        if constexpr (std::is_same_v<Error, std::system_error>) {
            assert(e.code().value() == code);
        }
    }
}

int main() {
    WritableFile file;
    Expect<std::logic_error>([&]{ file.WriteAll("x", 1); });
    Expect<std::logic_error>([&]{ file.SyncFile(); });
    Expect<std::logic_error>([&]{ file.Truncate(); });
    std::cout << "[PASS] 1. Closed file operations rejected\n";

    char path[] = "wrapper-XXXXXX";
    int fd = ::mkstemp(path);
    assert(fd >= 0);
    assert(::close(fd) == 0);
    auto contents = [&] {
        std::ifstream in(path, std::ios::binary);
        assert(in);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    file.OpenAppend(path);
    write_error = EINTR;
    short_write = true;
    file.WriteAll("ab\0cd", 5);
    stall = true;
    Expect<std::runtime_error>([&]{ file.WriteAll("x", 1); });
    write_error = ENOSPC;
    Expect<std::system_error>([&]{ file.WriteAll("x", 1); }, ENOSPC);
    assert(contents() == std::string("ab\0cd", 5));
    std::cout << "[PASS] 2. Interrupted, partial, stalled and failed writes\n";

    sync_error = EINTR;
    file.SyncFile();
    sync_error = EIO;
    Expect<std::system_error>([&]{ file.SyncFile(); }, EIO);
    truncate_error = EIO;
    Expect<std::system_error>([&]{ file.Truncate(); }, EIO);
    assert(std::filesystem::file_size(path) == 5);
    seek_error = EIO;
    Expect<std::system_error>([&]{ file.Truncate(); }, EIO);
    assert(std::filesystem::file_size(path) == 0);
    std::cout << "[PASS] 3. Sync, truncate and seek failures reported\n";

    file.WriteAll("old", 3);
    truncate_error = EINTR;
    file.Truncate();
    file.SyncFile();
    assert(std::filesystem::file_size(path) == 0);
    file.WriteAll("new", 3);
    file.SyncFile();
    file.Close();
    assert(contents() == "new");
    std::filesystem::remove(path);
    std::cout << "[PASS] 4. Truncate, sync, append and reopen\n";

    file.OpenExclusive(path);
    file.WriteAll("original", 8);
    Expect<std::logic_error>([&]{ file.OpenExclusive(path); });
    file.Close();
    Expect<std::system_error>([&]{ file.OpenExclusive(path); }, EEXIST);
    assert(!file.IsOpen());
    assert(contents() == "original");
    std::filesystem::remove(path);
    std::cout << "[PASS] 5. Exclusive creation preserves existing bytes\n";

    sync_error = EINTR;
    WritableFile::SyncDir(".");
    sync_error = EIO;
    Expect<std::system_error>([]{ WritableFile::SyncDir("."); }, EIO);
    Expect<std::system_error>([&]{ WritableFile::SyncDir(path); }, ENOENT);
    file.OpenExclusive(path);
    file.Close();
    Expect<std::system_error>([&]{ WritableFile::SyncDir(path); }, ENOTDIR);
    std::filesystem::remove(path);
    std::cout << "[PASS] 6. Directory sync retries interrupts and reports errors\n";
}
