#pragma once

#include <sys/file.h>
#include <unistd.h>

#include <cerrno>
#include <span>
#include <system_error>
#include <utility>

#ifdef __APPLE__
#include <fcntl.h>
#endif

namespace quorumkit::storage {

// Who can drop a directory lock after a fork? Only the process that
// took it. A child can still close its own copy of the descriptor.
class File {
 public:
  explicit File(int fd) : fd_{fd} {}

  ~File() {
    if (lock_owner_ != 0 && lock_owner_ == getpid()) {
      // Closing a descriptor need not drop the last reference to the file.
      while (flock(fd_, LOCK_UN) < 0 && errno == EINTR) {
      }
    }

    if (fd_ >= 0) {
      close(fd_);
    }
  }

  File(const File&) = delete;
  File& operator=(const File&) = delete;

  File(File&& other) noexcept : fd_{std::exchange(other.fd_, -1)}, lock_owner_{std::exchange(other.lock_owner_, 0)} {}

  File& operator=(File&& other) noexcept {
    File next{std::move(other)};
    std::swap(fd_, next.fd_);
    std::swap(lock_owner_, next.lock_owner_);
    return *this;
  }

  int Get() const { return fd_; }

  // A writer must check for a delayed error before sealing its file.
  // Never retry close. The descriptor number can already be in use again.
  [[nodiscard]] std::error_code CloseWriter() {
    if (lock_owner_ != 0 || fd_ < 0) {
      return std::make_error_code(std::errc::operation_not_permitted);
    }
    if (close(std::exchange(fd_, -1)) != 0) {
      return {errno, std::generic_category()};
    }
    return {};
  }

  [[nodiscard]] int Lock(int flags) {
    const int result = flock(fd_, flags);
    if (result == 0) {
      lock_owner_ = getpid();
    }

    return result;
  }

 private:
  int fd_;
  pid_t lock_owner_ = 0;
};

inline std::error_code SysError() { return {errno, std::generic_category()}; }

inline std::error_code Corruption() { return std::make_error_code(std::errc::illegal_byte_sequence); }

inline std::error_code ReadAt(int fd, off_t offset, std::span<char> data) {
  while (!data.empty()) {
    const auto count = pread(fd, data.data(), data.size(), offset);
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }

      return SysError();
    }

    if (count == 0) {
      return std::make_error_code(std::errc::io_error);
    }

    offset += count;
    data = data.subspan(static_cast<std::size_t>(count));
  }

  return {};
}

inline std::error_code WriteAll(int fd, std::span<const char> data) {
  while (!data.empty()) {
    auto count = write(fd, data.data(), data.size());
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }

      return SysError();
    }

    if (count == 0) {
      return std::make_error_code(std::errc::io_error);
    }

    data = data.subspan(count);
  }

  return {};
}

inline std::error_code WriteAt(int fd, off_t offset, std::span<const char> data) {
  while (!data.empty()) {
    const auto count = pwrite(fd, data.data(), data.size(), offset);
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }

      return SysError();
    }

    if (count == 0) {
      return std::make_error_code(std::errc::io_error);
    }

    offset += count;
    data = data.subspan(static_cast<std::size_t>(count));
  }

  return {};
}

inline std::error_code SyncFile(int fd) {
#ifdef __APPLE__
  int rc = fcntl(fd, F_FULLFSYNC);
#else
  int rc = fsync(fd);
#endif

  return rc < 0 ? SysError() : std::error_code{};
}

inline std::error_code SyncDirectory(int fd) { return fsync(fd) < 0 ? SysError() : std::error_code{}; }

}  // namespace quorumkit::storage
