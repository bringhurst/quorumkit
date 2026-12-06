#include "proto_file.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <span>
#include <utility>

namespace quorumkit::braft::detail {
namespace {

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

std::error_code SysError() { return {errno, std::generic_category()}; }

std::error_code InvalidFile() { return std::make_error_code(std::errc::illegal_byte_sequence); }

std::error_code ReadAll(int fd, std::span<char> data) {
  while (!data.empty()) {
    auto count = read(fd, data.data(), data.size());
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }

      return SysError();
    }

    if (count == 0) {
      return InvalidFile();
    }

    data = data.subspan(count);
  }

  return {};
}

std::error_code WriteAll(int fd, std::span<const char> data) {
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

int SyncFile(int fd) {
#ifdef __APPLE__
  return fcntl(fd, F_FULLFSYNC);
#else
  return fsync(fd);
#endif
}

std::error_code WriteTemp(int directory, const char* name, std::string_view payload) {
  if (unlinkat(directory, name, 0) < 0 && errno != ENOENT) {
    return SysError();
  }

  File file{openat(directory, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644)};
  if (file.Get() < 0) {
    return SysError();
  }

  const auto length = htonl(static_cast<std::uint32_t>(payload.size()));
  if (auto ec = WriteAll(file.Get(), {reinterpret_cast<const char*>(&length), sizeof(length)})) {
    return ec;
  }

  if (auto ec = WriteAll(file.Get(), {payload.data(), payload.size()})) {
    return ec;
  }

  if (SyncFile(file.Get()) < 0) {
    return SysError();
  }

  return {};
}

}  // namespace

std::error_code ReadProtoFile(const std::filesystem::path& directory, const char* name, std::size_t max_size,
                              std::optional<std::string>& payload) {
  File dir{open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
  if (dir.Get() < 0) {
    return SysError();
  }

  File file{openat(dir.Get(), name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
  if (file.Get() < 0) {
    if (errno == ENOENT) {
      payload = std::nullopt;
      return {};
    }

    return SysError();
  }

  struct stat info{};
  if (fstat(file.Get(), &info) < 0) {
    return SysError();
  }

  if (!S_ISREG(info.st_mode)) {
    return InvalidFile();
  }

  std::uint32_t length = 0;
  if (auto ec = ReadAll(file.Get(), {reinterpret_cast<char*>(&length), sizeof(length)})) {
    return ec;
  }

  length = ntohl(length);
  if (length == 0 || length > max_size || info.st_size < 0 ||
      static_cast<uint64_t>(info.st_size) != uint64_t{length} + sizeof(length)) {
    return InvalidFile();
  }

  std::string data(length, '\0');
  if (auto ec = ReadAll(file.Get(), data)) {
    return ec;
  }

  payload = std::move(data);
  return {};
}

std::error_code WriteProtoFile(const std::filesystem::path& directory, const char* name, std::string_view payload) {
  if (payload.empty() || payload.size() > std::numeric_limits<int32_t>::max()) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  File dir{open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
  if (dir.Get() < 0) {
    return SysError();
  }

  const auto temp = std::string{name} + ".quorumkit.tmp";
  if (auto ec = WriteTemp(dir.Get(), temp.c_str(), payload)) {
    unlinkat(dir.Get(), temp.c_str(), 0);
    return ec;
  }

  if (renameat(dir.Get(), temp.c_str(), dir.Get(), name) < 0) {
    auto ec = SysError();
    unlinkat(dir.Get(), temp.c_str(), 0);
    return ec;
  }

  if (fsync(dir.Get()) < 0) {
    return SysError();
  }

  return {};
}

}  // namespace quorumkit::braft::detail
