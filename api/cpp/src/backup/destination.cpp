// Which file can a second worker see during a create? Write a private
// file, sync it and switch the name only if it is still unused.
#include "destination.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <stdexcept>

#include "../instance.hpp"
#include "../storage/file.hpp"
#include "publish.hpp"

namespace quorumkit::backup {
namespace {

using storage::File;
constexpr int kDirectory = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
constexpr size_t kChunk = 64 * 1024;

void Check(std::error_code error) {
  if (error) throw std::system_error(error);
}

}  // namespace

void ValidateKey(const Key& key, uint64_t length) {
  // One canonical spelling also works on case-insensitive filesystems.
  for (const auto* name : {&key.instance, &key.job}) {
    if (name->empty() || name->size() > 128 ||
        name->find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") != std::string::npos) {
      throw std::invalid_argument("Invalid archive key");
    }
  }
  // Allow framing on an 8 MiB part. A full manifest can name many parts.
  const auto limit = key.part ? 8 * 1024 * 1024 + 4096u : 32 * 1024 * 1024u;
  if (length > limit) throw std::length_error("Archive object too large");
}

namespace {

File Child(int parent, const char* name, bool create) {
  if (create && mkdirat(parent, name, 0700) < 0 && errno != EEXIST) {
    throw std::system_error(storage::SysError());
  }
  File child(openat(parent, name, kDirectory));
  if (child.Get() < 0) throw std::system_error(storage::SysError());
  // A previous publisher can have died after mkdir. Sync an existing
  // name too before a new creation can depend on that directory.
  if (create) Check(storage::SyncDirectory(parent));
  return child;
}

File Parent(int root, const Key& key, bool create) {
  auto version = Child(root, "v1", create);
  auto instance = Child(version.Get(), key.instance.c_str(), create);
  auto job = Child(instance.Get(), key.job.c_str(), create);

  // A stale writer cannot recreate a deleted part under its old key.
  struct stat retired{};
  if (fstatat(job.Get(), "retired", &retired, AT_SYMLINK_NOFOLLOW) == 0) {
    throw std::system_error(std::make_error_code(std::errc::operation_not_permitted));
  }
  if (errno != ENOENT) throw std::system_error(storage::SysError());
  if (key.part) return Child(job.Get(), "parts", create);
  return job;
}

std::string Name(const Key& key) { return key.part ? std::to_string(*key.part) : "manifest"; }

void CheckFile(const struct stat& info) {
  if (!S_ISREG(info.st_mode) || info.st_nlink != 1 || info.st_size < 0) {
    throw std::runtime_error("Expected a private archive object");
  }
}

// Private names have no meaning to the reader. A crash can leave one
// behind. A fresh attempt must never reopen or truncate that file.
class Stage {
 public:
  Stage(int directory, Deadline deadline) : directory_(directory) {
    for (;;) {
      deadline.Check();
      name_ = ".part-" + std::to_string(getpid()) + "-" + std::to_string(NewInstance());
      file_ = File(openat(directory_, name_.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
      if (file_.Get() >= 0) return;
      if (errno != EEXIST) throw std::system_error(storage::SysError());
    }
  }

  ~Stage() {
    if (!name_.empty()) unlinkat(directory_, name_.c_str(), 0);
  }

  void Write(uint64_t length, const SourceRead& read, Deadline deadline) {
    std::array<char, kChunk> buffer;
    uint64_t offset = 0;
    while (offset < length) {
      deadline.Check();
      const auto count = std::min<uint64_t>(length - offset, buffer.size());
      auto block = std::span(buffer).first(count);
      read(offset, block);
      deadline.Check();
      Check(storage::WriteAll(file_.Get(), block));
      offset += count;
    }
    Check(storage::SyncFile(file_.Get()));
    Check(file_.CloseWriter());
  }

  Creation Commit(const std::string& name, Deadline deadline) {
    deadline.Check();
    if (detail::PublishNew(directory_, name_.c_str(), name.c_str()) < 0) {
      if (errno == EEXIST) return Creation::kExists;
      if (errno == EIO) return Creation::kUnknown;
      throw std::system_error(storage::SysError());
    }

    name_.clear();
    if (storage::SyncDirectory(directory_) || deadline.stop.stop_requested() ||
        Deadline::Clock::now() >= deadline.end) {
      return Creation::kUnknown;
    }
    return Creation::kCreated;
  }

 private:
  int directory_;
  std::string name_;
  File file_{-1};
};

class Folder final : public Destination {
 public:
  explicit Folder(const std::filesystem::path& path) : root_(open(path.c_str(), kDirectory)) {
    // Restores and publishers share a site lease. Offline maintenance
    // requires every handle to close, including the remote gateway's.
    if (root_.Get() < 0 || root_.Lock(LOCK_SH | LOCK_NB) < 0) throw std::system_error(storage::SysError());
  }

  Creation Create(const Key& key, uint64_t length, const SourceRead& read, Deadline deadline) override {
    ValidateKey(key, length);
    deadline.Check();
    auto parent = Parent(root_.Get(), key, true);
    const auto name = Name(key);
    struct stat info{};
    if (fstatat(parent.Get(), name.c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0) {
      CheckFile(info);
      return Creation::kExists;
    }
    if (errno != ENOENT) throw std::system_error(storage::SysError());

    Stage stage(parent.Get(), deadline);
    stage.Write(length, read, deadline);
    return stage.Commit(name, deadline);
  }

  void Open(const Key& key, uint64_t length, const Sink& write, Deadline deadline) override {
    ValidateKey(key, length);
    deadline.Check();
    auto parent = Parent(root_.Get(), key, false);
    File file(openat(parent.Get(), Name(key).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (file.Get() < 0) throw std::system_error(storage::SysError());
    struct stat info{};
    if (fstat(file.Get(), &info) < 0) throw std::system_error(storage::SysError());
    CheckFile(info);
    if (static_cast<uint64_t>(info.st_size) != length) throw std::runtime_error("Wrong archive object length");

    std::array<char, kChunk> buffer;
    uint64_t offset = 0;
    while (offset < length) {
      deadline.Check();
      const auto count = std::min<uint64_t>(length - offset, buffer.size());
      auto block = std::span(buffer).first(count);
      Check(storage::ReadAt(file.Get(), static_cast<off_t>(offset), block));
      write(block);
      offset += count;
    }

    // Resolve a lost create reply even if its directory sync failed.
    Check(storage::SyncDirectory(parent.Get()));
    deadline.Check();
  }

 private:
  File root_;
};

}  // namespace

void Deadline::Check() const {
  if (stop.stop_requested()) throw std::system_error(std::make_error_code(std::errc::operation_canceled));
  if (Clock::now() >= end) throw std::system_error(std::make_error_code(std::errc::timed_out));
}

std::unique_ptr<Destination> Directory(const std::filesystem::path& root) { return std::make_unique<Folder>(root); }

void StoreExact(Destination& destination, const Key& key, std::string_view bytes, Deadline deadline) {
  const auto read = [&](uint64_t offset, std::span<char> out) {
    if (offset > bytes.size() || out.size() > bytes.size() - offset) throw std::out_of_range("Archive source range");
    std::ranges::copy(bytes.substr(offset, out.size()), out.begin());
  };
  (void)destination.Create(key, bytes.size(), read, deadline);

  // Creation, an existing key and a lost reply all need the same proof.
  // Do not infer success from a listing or retry under a different key.
  auto remaining = bytes;
  destination.Open(
      key, bytes.size(),
      [&](std::span<const char> block) {
        if (!remaining.starts_with(std::string_view(block.data(), block.size()))) {
          throw std::runtime_error("Archive object differs from the prepared bytes");
        }
        remaining.remove_prefix(block.size());
      },
      deadline);
  if (!remaining.empty()) throw std::runtime_error("Short archive read");
}

}  // namespace quorumkit::backup
