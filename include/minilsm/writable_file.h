#pragma once

#include <fcntl.h>
#include <stdio.h>  // renameat2, RENAME_NOREPLACE
#include <unistd.h>
#include <cerrno>
#include <stdexcept>
#include <system_error>
#include <string>
#include <cstddef>

class WritableFile {
private:
    int fd_ = -1;

public:
    WritableFile() = default;
    ~WritableFile() noexcept{
        if(fd_ >= 0){
            ::close(fd_);
        }
    }

    WritableFile(const WritableFile&) = delete;
    WritableFile& operator=(const WritableFile&) = delete;

    void OpenAppend(const std::string& path){
         if (IsOpen()) {
            throw std::logic_error("File is already open");
        }

        int new_fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 
                        0644);
        if(new_fd == -1){
            int err = errno;
            throw std::system_error(err, std::generic_category(), "Failed to open file: " + path);
        }

        fd_ = new_fd;
    }

    void OpenExclusive(const std::string& path) {
        if (IsOpen()) {
            throw std::logic_error("File is already open");
        }

        // Check and create in one syscall so a collision cannot overwrite an SST.
        int fd;
        do {
            fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        } while (fd == -1 && errno == EINTR);

        if (fd == -1) {
            const int err = errno;
            throw std::system_error(err, std::generic_category(), "Failed to create file: " + path);
        }
        fd_ = fd;
    }

    void WriteAll(const char* data, size_t size){
        if (fd_ < 0) {
            throw std::logic_error("Cannot write to a closed file descriptor");
        }

        size_t total_written = 0;

        while(total_written < size){
            ssize_t written = ::write(fd_, data+total_written, size-total_written);

            if(written < 0){
                if(errno == EINTR){
                    continue;
                }

                throw std::system_error(errno, std::generic_category(), "write failed");
            }

            if(written==0){
                throw std::runtime_error("write made no progress");
            }
            
            total_written += static_cast<size_t>(written);
        }
    }

    void SyncFile() {
        if (!IsOpen()) {
            throw std::logic_error("Cannot sync a closed file");
        }

        while (::fsync(fd_) == -1) {
            const int err = errno;
            if (err != EINTR) {
                throw std::system_error(err, std::generic_category(), "fsync failed");
            }
        }
    }

    // Atomically publish the completed SST without replacing an existing file.
    static void RenameNoReplace(const std::string& from, const std::string& to) {
        if (::renameat2(AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(),
                        RENAME_NOREPLACE) == -1) {
            const int err = errno;
            throw std::system_error(err, std::generic_category(), "Failed to publish " + to);
        }
    }

    // Replace the previous MANIFEST atomically. SSTables still use RenameNoReplace.
    static void RenameReplace(const std::string& from, const std::string& to) {
        if (::rename(from.c_str(), to.c_str()) == -1) {
            const int err = errno;
            throw std::system_error(err, std::generic_category(), "Failed to replace " + to);
        }
    }

    // Persist directory entries independently of any open SST file.
    static void SyncDir(const std::string& directory) {
        WritableFile dir;
        do {
            dir.fd_ = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        } while (dir.fd_ == -1 && errno == EINTR);

        if (dir.fd_ == -1) {
            const int err = errno;
            throw std::system_error(err, std::generic_category(),
                                    "Failed to open directory: " + directory);
        }
        dir.SyncFile();
        dir.Close();
    }

    // Clear the file in place. The caller decides when to sync the change.
    void Truncate() {
        if (!IsOpen()) {
            throw std::logic_error("Cannot truncate a closed file");
        }

        while (::ftruncate(fd_, 0) == -1) {
            const int err = errno;
            if (err != EINTR) {
                throw std::system_error(err, std::generic_category(), "ftruncate failed");
            }
        }

        // ftruncate changes the length but leaves the current offset unchanged.
        if (::lseek(fd_, 0, SEEK_SET) == -1) {
            const int err = errno;
            throw std::system_error(err, std::generic_category(), "seek after truncate failed");
        }
    }

    void Close(){
        if(fd_ < 0) return;

        int fd = fd_;
        fd_ = -1;

        if (::close(fd) < 0) {
            throw std::system_error(errno, std::generic_category(), "close failed");
        }
    }

    bool IsOpen() const noexcept{
        return fd_>=0;
    }
};
