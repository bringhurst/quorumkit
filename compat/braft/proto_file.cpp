#include "storage/proto_file.hpp"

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

#include "storage/file.hpp"

namespace quorumkit::braft::detail {
namespace {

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
      return Corruption();
    }

    data = data.subspan(count);
  }

  return {};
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

  if (auto ec = SyncFile(file.Get())) {
    return ec;
  }

  // A late write error must reach the caller before rename makes the
  // new vote, first index or snapshot visible on the next open.
  return file.CloseWriter();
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
    return Corruption();
  }

  std::uint32_t length = 0;
  if (auto ec = ReadAll(file.Get(), {reinterpret_cast<char*>(&length), sizeof(length)})) {
    return ec;
  }

  length = ntohl(length);
  if (length == 0 || length > max_size || info.st_size < 0 ||
      static_cast<uint64_t>(info.st_size) != uint64_t{length} + sizeof(length)) {
    return Corruption();
  }

  std::string data(length, '\0');
  if (auto ec = ReadAll(file.Get(), data)) {
    return ec;
  }

  payload = std::move(data);
  return {};
}

FileWrite WriteProtoFile(const std::filesystem::path& directory, const char* name, std::string_view payload) {
  if (payload.empty() || payload.size() > std::numeric_limits<int32_t>::max()) {
    return {Publication::kUnchanged, std::make_error_code(std::errc::invalid_argument)};
  }

  File dir{open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
  if (dir.Get() < 0) {
    return {Publication::kUnchanged, SysError()};
  }

  const auto temp = std::string{name} + ".quorumkit.tmp";
  if (auto ec = WriteTemp(dir.Get(), temp.c_str(), payload)) {
    unlinkat(dir.Get(), temp.c_str(), 0);
    return {Publication::kUnchanged, ec};
  }

  if (renameat(dir.Get(), temp.c_str(), dir.Get(), name) < 0) {
    const auto ec = SysError();
    // POSIX rename can report EIO after changing the destination.
    // Keep the files for inspection if we cannot tell which name won.
    if (ec == std::errc::io_error) {
      return {Publication::kUncertain, ec};
    }
    unlinkat(dir.Get(), temp.c_str(), 0);
    return {Publication::kUnchanged, ec};
  }

  if (auto ec = SyncDirectory(dir.Get())) {
    return {Publication::kUncertain, ec};
  }
  return {Publication::kPublished, {}};
}

}  // namespace quorumkit::braft::detail
