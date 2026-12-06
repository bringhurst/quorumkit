#include "quorumkit/braft/hard_state.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <span>
#include <string_view>

#include "stable_meta.pb.h"

namespace quorumkit::braft {
namespace {

constexpr char kFileName[] = "raft_meta";
constexpr char kTempName[] = "raft_meta.quorumkit.tmp";
constexpr std::string_view kNoPeer = "0.0.0.0:0:0";
constexpr std::string_view kNoPeerWithRole = "0.0.0.0:0:0:0";
constexpr std::size_t kMaxPayload = 4096;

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
      return std::make_error_code(std::errc::illegal_byte_sequence);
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

std::error_code WriteTemp(int directory, std::span<const char> payload) {
  File file{openat(directory, kTempName, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644)};
  if (file.Get() < 0) {
    return SysError();
  }

  const auto length = htonl(static_cast<std::uint32_t>(payload.size()));
  if (auto ec = WriteAll(file.Get(), {reinterpret_cast<const char*>(&length), sizeof(length)})) {
    return ec;
  }

  if (auto ec = WriteAll(file.Get(), payload)) {
    return ec;
  }

  if (SyncFile(file.Get()) < 0) {
    return SysError();
  }

  return {};
}

bool IsVote(std::string_view peer) { return peer != kNoPeer && peer != kNoPeerWithRole; }

bool IsPeerString(std::string_view peer) { return !peer.empty() && peer.find('\0') == std::string_view::npos; }

}  // namespace

std::error_code LoadHardState(const std::filesystem::path& directory, HardState& state) {
  File dir{open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
  if (dir.Get() < 0) {
    return SysError();
  }

  File file{openat(dir.Get(), kFileName, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
  if (file.Get() < 0) {
    if (errno == ENOENT) {
      state = {};
      return {};
    }

    return SysError();
  }

  struct stat info{};
  if (fstat(file.Get(), &info) < 0) {
    return SysError();
  }

  if (!S_ISREG(info.st_mode)) {
    return std::make_error_code(std::errc::illegal_byte_sequence);
  }

  std::uint32_t length = 0;
  if (auto ec = ReadAll(file.Get(), {reinterpret_cast<char*>(&length), sizeof(length)})) {
    return ec;
  }

  length = ntohl(length);
  if (length == 0 || length > kMaxPayload || info.st_size != static_cast<off_t>(sizeof(length) + length)) {
    return std::make_error_code(std::errc::illegal_byte_sequence);
  }

  std::string payload(length, '\0');
  if (auto ec = ReadAll(file.Get(), payload)) {
    return ec;
  }

  compat::wire::StableMeta meta;
  if (!meta.ParseFromString(payload) || meta.term() < 0 || !IsPeerString(meta.votedfor())) {
    return std::make_error_code(std::errc::illegal_byte_sequence);
  }

  state = HardState{.term = meta.term(), .voted_for = std::nullopt};
  if (IsVote(meta.votedfor())) {
    state.voted_for = meta.votedfor();
  }

  return {};
}

std::error_code SaveHardState(const std::filesystem::path& directory, const HardState& state) {
  if (state.term < 0 || (state.voted_for && (!IsVote(*state.voted_for) || !IsPeerString(*state.voted_for)))) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  compat::wire::StableMeta meta;
  meta.set_term(state.term);
  meta.set_votedfor(state.voted_for ? *state.voted_for : std::string{kNoPeer});
  if (meta.ByteSizeLong() > kMaxPayload) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  std::string payload;
  if (!meta.SerializeToString(&payload)) {
    return std::make_error_code(std::errc::io_error);
  }

  File dir{open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
  if (dir.Get() < 0) {
    return SysError();
  }

  if (auto ec = WriteTemp(dir.Get(), payload)) {
    unlinkat(dir.Get(), kTempName, 0);
    return ec;
  }

  if (renameat(dir.Get(), kTempName, dir.Get(), kFileName) < 0) {
    auto ec = SysError();
    unlinkat(dir.Get(), kTempName, 0);
    return ec;
  }

  if (fsync(dir.Get()) < 0) {
    return SysError();
  }

  return {};
}

}  // namespace quorumkit::braft
