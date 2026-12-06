#ifndef QUORUMKIT_BRAFT_FILE_HPP
#define QUORUMKIT_BRAFT_FILE_HPP

#include <unistd.h>

#include <cerrno>
#include <span>
#include <system_error>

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

  int Get() const { return fd_; }

 private:
  int fd_;
};

inline std::error_code SysError() { return {errno, std::generic_category()}; }

inline std::error_code Corruption() { return std::make_error_code(std::errc::illegal_byte_sequence); }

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
