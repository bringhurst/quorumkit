#include "quorumkit/braft/snapshot_files.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>

#include <algorithm>
#include <limits>
#include <set>
#include <string_view>
#include <utility>

#include "quorumkit/braft/file_pieces.hpp"
#include "snapshot_budget.hpp"
#include "snapshot_directories.hpp"
#include "snapshot_names.hpp"
#include "snapshot_payload.hpp"
#include "snapshot_transfer.pb.h"
#include "storage/file.hpp"

namespace quorumkit::braft {
namespace {

namespace wire = compat::wire;

constexpr std::size_t kMaxRequestBytes = 4096;
constexpr int kReadFlags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;

// Names were checked when the manifest was loaded. Open each component
// without following symlinks so a file read cannot leave the snapshot.
detail::File OpenSnapshotFile(int root, std::string_view name, std::error_code& ec) {
  detail::File directory{fcntl(root, F_DUPFD_CLOEXEC, 0)};
  if (directory.Get() < 0) {
    ec = detail::SysError();
    return directory;
  }

  for (;;) {
    const auto end = name.find('/');
    const std::string component{name.substr(0, end)};
    const int flags = kReadFlags | (end == std::string_view::npos ? 0 : O_DIRECTORY);
    detail::File next{openat(directory.Get(), component.c_str(), flags)};
    if (next.Get() < 0) {
      ec = detail::SysError();
      return next;
    }

    if (end == std::string_view::npos) {
      ec.clear();
      return next;
    }

    directory = std::move(next);
    name.remove_prefix(end + 1);
  }
}

std::error_code ReadFileSize(int fd, off_t& size) {
  struct stat info{};
  if (fstat(fd, &info) < 0) {
    return detail::SysError();
  }

  if (!S_ISREG(info.st_mode) || info.st_size < 0) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  size = info.st_size;
  return {};
}

bool ValidOptions(const SnapshotFiles::Options& options) {
  return options.reader_id != 0 && options.max_chunk_bytes != 0 &&
         options.max_chunk_bytes <= std::numeric_limits<int32_t>::max();
}

std::error_code OpenPosixPayload(int root, std::string_view name, SnapshotFiles::Payload& payload) {
  std::error_code ec;
  auto file = OpenSnapshotFile(root, name, ec);
  if (ec) {
    return ec;
  }

  off_t size;
  if (auto error = ReadFileSize(file.Get(), size)) {
    return error;
  }

  payload = {
      .size = static_cast<uint64_t>(size),
      .read = [handle = std::make_shared<detail::File>(std::move(file))](uint64_t offset, std::span<char> bytes) {
        return detail::ReadAt(handle->Get(), static_cast<off_t>(offset), bytes);
      }};
  return {};
}

std::error_code ReadChunk(const SnapshotFiles::OpenPayload& open, const wire::GetFileRequest& request,
                          const SnapshotFiles::Options& options, std::string& bytes, bool& eof) {
  SnapshotFiles::Payload file;
  if (auto ec = open(request.filename(), file)) {
    return ec;
  }

  constexpr auto max_length = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
  if (static_cast<bool>(file.read) == static_cast<bool>(file.read_some) || file.size > max_length) {
    return std::make_error_code(std::errc::io_error);
  }

  const auto offset = static_cast<uint64_t>(request.offset());
  const auto length = file.read ? file.size : max_length;
  if (offset >= length) {
    bytes.clear();
    eof = true;
    return {};
  }

  const auto remaining = length - offset;
  const auto count = std::min(remaining, static_cast<uint64_t>(request.count()));
  if (count > options.max_chunk_bytes && !request.read_partly()) {
    return std::make_error_code(std::errc::message_size);
  }

  const auto max_bytes = static_cast<std::size_t>(std::min<uint64_t>(count, options.max_chunk_bytes));
  detail::SnapshotBudget budget(options.rate_limit.get(), max_bytes);
  const auto allowed = budget.Available();
  if (allowed == 0 || (allowed < max_bytes && !request.read_partly())) {
    return std::make_error_code(std::errc::resource_unavailable_try_again);
  }

  bytes.resize(allowed);

  if (file.read) {
    if (auto ec = file.read(offset, bytes)) {
      return ec;
    }

    eof = allowed == remaining;
  } else {
    std::size_t read = 0;
    eof = false;
    if (auto ec = file.read_some(offset, bytes, read, eof)) {
      return ec;
    }

    if (read > allowed || (!eof && (read == 0 || read == remaining))) {
      return std::make_error_code(std::errc::io_error);
    }

    bytes.resize(read);
  }

  budget.Consume(bytes.size());
  return {};
}

}  // namespace

std::optional<uint64_t> detail::LinkSnapshotPayload(int root, std::string_view name, const std::filesystem::path& path,
                                                    uint64_t budget) {
  std::error_code ec;
  const auto file = OpenSnapshotFile(root, name, ec);
  struct stat source{};
  if (ec || fstat(file.Get(), &source) != 0 || !S_ISREG(source.st_mode) || source.st_size < 0 ||
      static_cast<uint64_t>(source.st_size) > budget) {
    return std::nullopt;
  }

  const std::string relative(name);
  if (linkat(root, relative.c_str(), AT_FDCWD, path.c_str(), 0) != 0) {
    return std::nullopt;
  }

  // Match the file opened without symlinks. The stage has no other writers.
  struct stat linked{};
  if (lstat(path.c_str(), &linked) != 0 || linked.st_dev != source.st_dev || linked.st_ino != source.st_ino) {
    (void)unlink(path.c_str());
    return std::nullopt;
  }

  return static_cast<uint64_t>(source.st_size);
}

std::error_code detail::LoadRestorableSnapshot(const std::filesystem::path& storage,
                                               std::optional<PublishedSnapshot>& snapshot) {
  std::optional<PublishedSnapshot> latest;
  if (auto ec = LoadLatestSnapshot(storage, latest)) {
    return ec;
  }

  if (latest) {
    const File directory(open(latest->directory.c_str(), kReadFlags | O_DIRECTORY));
    if (directory.Get() < 0) {
      return SysError();
    }

    for (const auto& entry : latest->manifest.files) {
      std::error_code ec;
      const auto file = OpenSnapshotFile(directory.Get(), entry.name, ec);
      if (ec) {
        return ec;
      }

      off_t size;
      if (auto error = ReadFileSize(file.Get(), size)) {
        return error;
      }
    }

    // A failed publish may have renamed the snapshot without syncing
    // its name. Make the name durable before recovery can compact the log.
    const File root(open(storage.c_str(), kReadFlags | O_DIRECTORY));
    if (root.Get() < 0) {
      return SysError();
    }

    if (auto ec = SyncDirectory(root.Get())) {
      return ec;
    }
  }

  snapshot = std::move(latest);
  return {};
}

namespace {

// The directory lease excludes writers. A pinned reader can keep using
// the old files throughout the count. Never follow links while measuring.
std::error_code CountFiles(const std::filesystem::path& path, bool busy, SnapshotPrune& report) {
  std::error_code ec;
  std::filesystem::recursive_directory_iterator files(path, ec);
  for (; !ec && files != std::filesystem::recursive_directory_iterator{}; files.increment(ec)) {
    const auto type = files->symlink_status(ec).type();
    if (ec) {
      return ec;
    }
    if (type != std::filesystem::file_type::regular) {
      continue;
    }
    if (!busy) {
      ++report.removed_files;
      continue;
    }

    const auto length = files->file_size(ec);
    if (ec) {
      return ec;
    }
    if (length > UINT64_MAX - report.remaining_bytes) {
      return std::make_error_code(std::errc::value_too_large);
    }
    report.remaining_bytes += length;
  }
  return ec;
}

}  // namespace

std::error_code PruneSnapshots(const std::filesystem::path& storage, int64_t active_index, SnapshotPrune* report) {
  const detail::File root(open(storage.c_str(), kReadFlags | O_DIRECTORY));
  if (root.Get() < 0) {
    return detail::SysError();
  }

  std::optional<PublishedSnapshot> latest;
  if (auto ec = detail::LoadRestorableSnapshot(storage, latest)) {
    return ec;
  }

  if (!latest || latest->manifest.index != active_index) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  detail::SnapshotDirectories directories;
  if (auto ec = detail::ListSnapshots(storage, directories)) {
    return ec;
  }

  SnapshotPrune pass{.active_index = active_index};
  bool removed = false;
  for (const auto& [index, path] : directories) {
    if (index >= active_index) {
      break;
    }

    detail::File directory(open(path.c_str(), kReadFlags | O_DIRECTORY));
    if (directory.Get() < 0) {
      return detail::SysError();
    }

    const bool busy = directory.Lock(LOCK_EX | LOCK_NB) != 0;
    if (busy && errno != EWOULDBLOCK) {
      return detail::SysError();
    }
    if (report) {
      if (auto ec = CountFiles(path, busy, pass)) {
        return ec;
      }
    }
    if (busy) {
      ++pass.busy_generations;
      continue;
    }

    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    if (ec) {
      return ec;
    }

    removed = true;
  }

  if (removed) {
    if (auto ec = detail::SyncDirectory(root.Get())) {
      return ec;
    }
  }
  if (report) {
    *report = pass;
  }
  return {};
}

struct SnapshotFiles::Impl {
  Options options;
  OpenPayload open;
  std::string remote_manifest;
  std::set<std::string, std::less<>> files;
};

SnapshotFiles::SnapshotFiles(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
SnapshotFiles::~SnapshotFiles() = default;

std::unique_ptr<SnapshotFiles> SnapshotFiles::Open(const std::filesystem::path& directory, Options options,
                                                   std::error_code& ec) {
  if (!ValidOptions(options)) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return nullptr;
  }

  auto root = std::make_shared<detail::File>(open(directory.c_str(), kReadFlags | O_DIRECTORY));
  if (root->Get() < 0 || root->Lock(LOCK_SH | LOCK_NB) != 0) {
    ec = detail::SysError();
    return nullptr;
  }

  SnapshotManifest manifest;
  if ((ec = LoadSnapshotManifest(directory, manifest))) {
    return nullptr;
  }

  return Open(
      manifest, [root = std::move(root)](auto name, auto& file) { return OpenPosixPayload(root->Get(), name, file); },
      std::move(options), ec);
}

std::unique_ptr<SnapshotFiles> SnapshotFiles::Open(const SnapshotManifest& manifest, OpenPayload open, Options options,
                                                   std::error_code& ec) {
  if (!ValidOptions(options) || !open) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return nullptr;
  }

  auto impl = std::make_unique<Impl>();
  if ((ec = EncodeRemoteSnapshotManifest(manifest, impl->remote_manifest))) {
    return nullptr;
  }

  impl->options = std::move(options);
  impl->open = std::move(open);
  for (const auto& file : manifest.files) {
    impl->files.insert(file.name);
  }

  return std::unique_ptr<SnapshotFiles>{new SnapshotFiles(std::move(impl))};
}

std::error_code SnapshotFiles::GetFile(const RpcPacket& request, RpcPacket& response) const {
  wire::GetFileRequest message;
  if (!request.attachment.empty() || request.body.size() > kMaxRequestBytes || !message.ParseFromString(request.body) ||
      message.offset() < 0 || message.count() <= 0) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (message.reader_id() != impl_->options.reader_id) {
    return std::make_error_code(std::errc::no_such_file_or_directory);
  }

  std::string bytes;
  bool eof = true;
  std::string_view payload;
  if (message.filename() == detail::kSnapshotMetadataName) {
    if (message.offset() != 0) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    // braft reads the whole unframed manifest in one call.
    payload = impl_->remote_manifest;
  } else {
    if (!impl_->files.contains(message.filename())) {
      return std::make_error_code(std::errc::operation_not_permitted);
    }

    if (auto ec = ReadChunk(impl_->open, message, impl_->options, bytes, eof)) {
      return ec;
    }

    payload = bytes;
  }

  RpcPacket packet;
  if (auto ec =
          EncodeFilePiece({.offset = static_cast<uint64_t>(message.offset()), .data = payload}, packet.attachment)) {
    return ec;
  }

  wire::GetFileResponse reply;
  reply.set_eof(eof);
  reply.set_read_size(static_cast<int64_t>(payload.size()));
  if (!reply.SerializeToString(&packet.body)) {
    return std::make_error_code(std::errc::io_error);
  }

  response = std::move(packet);
  return {};
}

}  // namespace quorumkit::braft
