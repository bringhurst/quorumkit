#ifndef QUORUMKIT_BRAFT_FILE_HPP
#define QUORUMKIT_BRAFT_FILE_HPP

#include <unistd.h>

#include <cerrno>
#include <span>
#include <system_error>
#include <utility>

#ifdef __APPLE__
#include <fcntl.h>
#endif

namespace quorumkit::braft::detail {

class File {
 public:
  explicit File(int fd) : fd_{fd} {}

  ~File() {
    if (fd_ >= 0) {
      close(fd_);
    }
  }

  File(const File&) = delete;
  File& operator=(const File&) = delete;

  File(File&& other) noexcept : fd_{std::exchange(other.fd_, -1)} {}

  File& operator=(File&& other) noexcept {
    File next{std::move(other)};
    std::swap(fd_, next.fd_);
    return *this;
  }

  int Get() const { return fd_; }

 private:
  int fd_;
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

}  // namespace quorumkit::braft::detail

#endif
