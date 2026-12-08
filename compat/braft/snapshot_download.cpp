#include "quorumkit/braft/snapshot_download.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "file.hpp"
#include "quorumkit/braft/file_pieces.hpp"
#include "snapshot_budget.hpp"
#include "snapshot_payload.hpp"
#include "snapshot_transfer.pb.h"

namespace quorumkit::braft {
namespace {

namespace wire = compat::wire;

constexpr int kReadDirectory = O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW;
constexpr std::size_t kMaxReplyBody = 4096;
constexpr char kSnapshotMeta[] = "__raft_snapshot_meta";
constexpr std::string_view kStagePrefix = "stage.";
constexpr std::string_view kStageSuffix = "XXXXXX";

std::error_code BadReply() { return std::make_error_code(std::errc::illegal_byte_sequence); }

struct Chunk {
  RpcPacket packet;
  uint64_t size = 0;
  bool eof = false;
};

class ChunkReader final {
 public:
  ChunkReader(int64_t reader_id, const SnapshotDownloadOptions& options, const StagedSnapshot::Fetch& fetch,
              const StagedSnapshot::WaitForRetry& retry)
      : reader_id_(reader_id), options_(options), fetch_(fetch), retry_(retry) {}

  [[nodiscard]] std::error_code Read(const std::string& name, uint64_t offset, Chunk& chunk) const {
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    for (;;) {
      const auto ec = ReadOnce(name, offset, chunk);
      if (ec != std::errc::resource_unavailable_try_again || !retry_) {
        return ec;
      }

      if (auto error = retry_(Clock::now() - started)) {
        return error;
      }
    }
  }

 private:
  [[nodiscard]] std::error_code ReadOnce(const std::string& name, uint64_t offset, Chunk& chunk) const {
    const bool manifest = name == kSnapshotMeta;
    detail::SnapshotBudget budget(manifest ? nullptr : options_.rate_limit.get(), options_.chunk_bytes);
    const auto count = budget.Available();
    if (count == 0) {
      return std::make_error_code(std::errc::resource_unavailable_try_again);
    }

    wire::GetFileRequest request;
    request.set_reader_id(reader_id_);
    request.set_filename(name);
    request.set_offset(static_cast<int64_t>(offset));
    request.set_count(static_cast<int64_t>(count));
    request.set_read_partly(true);

    RpcPacket call;
    if (!request.SerializeToString(&call.body)) {
      return std::make_error_code(std::errc::io_error);
    }

    RpcPacket packet;
    if (auto ec = fetch_(call, packet)) {
      return ec;
    }

    budget.Consume(std::min(count, packet.attachment.size()));
    wire::GetFileResponse reply;
    if (packet.body.size() > kMaxReplyBody || !reply.ParseFromString(packet.body) || !reply.has_read_size() ||
        reply.read_size() < 0 || (reply.read_size() == 0 && !reply.eof())) {
      return BadReply();
    }

    const auto size = static_cast<uint64_t>(reply.read_size());
    if (!manifest && size > count) {
      return BadReply();
    }

    // Each nonempty piece adds a 12-byte header. Check the reply size before
    // allocating the piece list.
    if (size <= std::numeric_limits<uint64_t>::max() / 13 && packet.attachment.size() > 13 * size) {
      return BadReply();
    }

    chunk = {.packet = std::move(packet), .size = size, .eof = reply.eof()};
    return {};
  }

  int64_t reader_id_;
  const SnapshotDownloadOptions& options_;
  const StagedSnapshot::Fetch& fetch_;
  const StagedSnapshot::WaitForRetry& retry_;
};

std::error_code FetchManifest(const ChunkReader& reader, SnapshotManifest& manifest) {
  Chunk chunk;
  if (auto ec = reader.Read(kSnapshotMeta, 0, chunk)) {
    return ec;
  }

  const auto size = chunk.size;

  // braft sends its whole manifest even when it exceeds the byte count in
  // the request. A manifest cannot contain sparse holes.
  if (!chunk.eof || size == 0 || size > kMaxSnapshotManifestBytes) {
    return BadReply();
  }

  std::vector<FilePiece> pieces;
  if (auto ec = DecodeFilePieces(chunk.packet.attachment, 0, size, pieces)) {
    return ec;
  }

  std::string payload;
  payload.reserve(static_cast<std::size_t>(size));
  for (const auto& piece : pieces) {
    if (piece.offset != payload.size()) {
      return BadReply();
    }

    payload.append(piece.data);
  }

  if (payload.size() != size) {
    return BadReply();
  }

  return DecodeRemoteSnapshotManifest(payload, manifest);
}

class LocalSnapshotFiles final {
 public:
  void Open(const std::filesystem::path& storage) {
    std::optional<PublishedSnapshot> latest;
    if (LoadLatestSnapshot(storage, latest) || !latest) {
      return;
    }

    detail::File directory(open(latest->directory.c_str(), kReadDirectory));
    if (directory.Get() < 0 || directory.Lock(LOCK_SH | LOCK_NB) != 0) {
      return;
    }

    for (auto& file : latest->manifest.files) {
      if (file.checksum && file.source != FileSource::kReference) {
        checksums_.emplace(std::move(file.name), std::move(*file.checksum));
      }
    }

    directory_ = std::move(directory);
  }

  bool Link(const SnapshotFile& file, const std::filesystem::path& path, uint64_t& budget) const {
    if (!file.checksum) {
      return false;
    }

    const auto it = checksums_.find(file.name);
    if (it == checksums_.end() || it->second != *file.checksum) {
      return false;
    }

    const auto linked = detail::LinkSnapshotPayload(directory_.Get(), file.name, path, budget);
    if (!linked) {
      return false;
    }

    budget -= *linked;
    return true;
  }

 private:
  detail::File directory_{-1};
  std::map<std::string, std::string> checksums_;
};

std::error_code FetchFile(const ChunkReader& reader, const std::string& name, const std::filesystem::path& path,
                          uint64_t& budget) {
  const detail::File file(open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
  if (file.Get() < 0) {
    return detail::SysError();
  }

  uint64_t offset = 0;
  for (;;) {
    Chunk chunk;
    if (auto ec = reader.Read(name, offset, chunk)) {
      return ec;
    }

    const auto size = chunk.size;
    if (size > budget || size > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) - offset) {
      return std::make_error_code(std::errc::file_too_large);
    }

    std::vector<FilePiece> pieces;
    if (auto ec = DecodeFilePieces(chunk.packet.attachment, offset, size, pieces)) {
      return ec;
    }

    for (auto piece : pieces) {
      if (auto ec =
              detail::WriteAt(file.Get(), static_cast<off_t>(piece.offset), {piece.data.data(), piece.data.size()})) {
        return ec;
      }
    }

    offset += size;
    budget -= size;
    if (chunk.eof) {
      break;
    }
  }

  // Holes can extend past the last piece in the reply.
  if (ftruncate(file.Get(), static_cast<off_t>(offset)) < 0) {
    return detail::SysError();
  }

  return detail::SyncFile(file.Get());
}

std::error_code SyncDirectories(const std::set<std::filesystem::path>& directories) {
  for (auto it = directories.rbegin(); it != directories.rend(); ++it) {
    const detail::File directory(open(it->c_str(), kReadDirectory));
    if (directory.Get() < 0) {
      return detail::SysError();
    }

    if (auto ec = detail::SyncDirectory(directory.Get())) {
      return ec;
    }
  }

  return {};
}

std::error_code SyncCapturedFiles(const std::filesystem::path& root, const SnapshotManifest& manifest,
                                  std::set<std::filesystem::path>& directories) {
  const auto invalid = std::make_error_code(std::errc::invalid_argument);
  std::set<std::string> names;
  for (const auto& file : manifest.files) {
    if (file.source == FileSource::kReference || !names.insert(file.name).second) {
      return invalid;
    }
  }

  std::error_code ec;
  const std::filesystem::recursive_directory_iterator end;
  for (std::filesystem::recursive_directory_iterator it(root, ec); it != end && !ec; it.increment(ec)) {
    const auto status = it->symlink_status(ec);
    if (ec) {
      return ec;
    }

    if (std::filesystem::is_directory(status)) {
      directories.insert(it->path());
      continue;
    }

    if (!std::filesystem::is_regular_file(status) || names.erase(it->path().lexically_relative(root).string()) == 0) {
      return invalid;
    }

    const detail::File file(open(it->path().c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (file.Get() < 0) {
      return detail::SysError();
    }

    if (auto error = detail::SyncFile(file.Get())) {
      return error;
    }
  }

  if (ec) {
    return ec;
  }

  return names.empty() ? std::error_code{} : invalid;
}

}  // namespace

std::error_code detail::RemoveAbandonedSnapshots(const std::filesystem::path& storage) {
  const File parent(open(storage.c_str(), kReadDirectory));
  if (parent.Get() < 0) {
    return SysError();
  }

  constexpr std::string_view alphabet = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
  std::vector<std::filesystem::path> abandoned;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(storage, ec), end; !ec && it != end; it.increment(ec)) {
    const auto name = it->path().filename().string();
    if (!name.starts_with(kStagePrefix) || name.size() != kStagePrefix.size() + kStageSuffix.size() ||
        name.find_first_not_of(alphabet, kStagePrefix.size()) != std::string::npos) {
      continue;
    }

    if (std::filesystem::is_directory(it->symlink_status(ec))) {
      abandoned.push_back(it->path());
    }
  }

  if (ec || abandoned.empty()) {
    return ec;
  }

  for (const auto& path : abandoned) {
    std::filesystem::remove_all(path, ec);
    if (ec) {
      return ec;
    }
  }

  return SyncDirectory(parent.Get());
}

std::error_code ParseSnapshotUri(std::string_view uri, RemoteSnapshotReader& reader) {
  constexpr std::string_view prefix = "remote://";
  const auto invalid = std::make_error_code(std::errc::invalid_argument);
  if (!uri.starts_with(prefix) || uri.find('\0') != std::string_view::npos) {
    return invalid;
  }

  uri.remove_prefix(prefix.size());
  const auto slash = uri.find('/');
  if (slash == 0 || slash == std::string_view::npos || uri.substr(0, slash).find(':') == std::string_view::npos) {
    return invalid;
  }

  const auto id = uri.substr(slash + 1);
  int64_t reader_id = 0;
  const auto end = id.data() + id.size();
  const auto parsed = std::from_chars(id.data(), end, reader_id);
  if (parsed.ec != std::errc{} || parsed.ptr != end || reader_id == 0) {
    return invalid;
  }

  reader = {.address = std::string(uri.substr(0, slash)), .reader_id = reader_id};
  return {};
}

StagedSnapshot::StagedSnapshot(std::filesystem::path directory) : directory_(std::move(directory)) {}

StagedSnapshot::~StagedSnapshot() {
  if (!Published()) {
    std::error_code ignored;
    std::filesystem::remove_all(directory_, ignored);
  }
}

std::unique_ptr<StagedSnapshot> StagedSnapshot::BeginLocal(const std::filesystem::path& storage, std::error_code& ec) {
  const detail::File parent(open(storage.c_str(), kReadDirectory));
  if (parent.Get() < 0) {
    ec = detail::SysError();
    return {};
  }

  auto directory = (storage / (std::string(kStagePrefix) + std::string(kStageSuffix))).string();
  if (!mkdtemp(directory.data())) {
    ec = detail::SysError();
    return {};
  }

  ec.clear();
  return std::unique_ptr<StagedSnapshot>(new StagedSnapshot(std::move(directory)));
}

std::error_code StagedSnapshot::SealLocal(SnapshotManifest manifest) {
  if (state_ != State::kWriting) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  state_ = State::kFailed;
  std::set<std::filesystem::path> directories{directory_};
  if (auto ec = SyncCapturedFiles(directory_, manifest, directories)) {
    return ec;
  }

  if (auto ec = SaveSnapshotManifest(directory_, manifest)) {
    return ec;
  }

  if (auto ec = SyncDirectories(directories)) {
    return ec;
  }

  manifest_ = std::move(manifest);
  state_ = State::kReady;
  return {};
}

std::unique_ptr<StagedSnapshot> StagedSnapshot::CaptureLocal(const std::filesystem::path& storage,
                                                             SnapshotManifest metadata, const Capture& capture,
                                                             std::error_code& ec) {
  if (!capture || !metadata.files.empty() || metadata.index <= 0 || metadata.term <= 0) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }

  auto stage = BeginLocal(storage, ec);
  if (!stage || (ec = capture(stage->directory_, metadata.files)) || (ec = stage->SealLocal(std::move(metadata)))) {
    return {};
  }

  return stage;
}

std::unique_ptr<StagedSnapshot> StagedSnapshot::Download(const std::filesystem::path& storage,
                                                         const SnapshotManifest& expected, int64_t reader_id,
                                                         SnapshotDownloadOptions options, const Fetch& fetch,
                                                         std::error_code& ec, const WaitForRetry& retry) {
  return Download(storage, &expected, reader_id, std::move(options), fetch, ec, retry);
}

std::unique_ptr<StagedSnapshot> StagedSnapshot::Download(const std::filesystem::path& storage, int64_t reader_id,
                                                         SnapshotDownloadOptions options, const Fetch& fetch,
                                                         std::error_code& ec, const WaitForRetry& retry) {
  return Download(storage, nullptr, reader_id, std::move(options), fetch, ec, retry);
}

std::unique_ptr<StagedSnapshot> StagedSnapshot::Download(const std::filesystem::path& storage,
                                                         const SnapshotManifest* expected, int64_t reader_id,
                                                         SnapshotDownloadOptions options, const Fetch& fetch,
                                                         std::error_code& ec, const WaitForRetry& retry) {
  if (!fetch || reader_id == 0 || options.chunk_bytes == 0 || options.chunk_bytes > kMaxSnapshotManifestBytes ||
      (expected && (expected->index <= 0 || expected->term <= 0))) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }

  const ChunkReader reader(reader_id, options, fetch, retry);
  SnapshotManifest manifest;
  if ((ec = FetchManifest(reader, manifest))) {
    return {};
  }

  if (expected && !SameSnapshotMetadata(manifest, *expected)) {
    ec = BadReply();
    return {};
  }

  auto stage = BeginLocal(storage, ec);
  if (!stage) {
    return {};
  }

  stage->manifest_ = std::move(manifest);
  LocalSnapshotFiles local_files;
  if (options.reuse_local_files) {
    local_files.Open(storage);
  }

  std::set<std::filesystem::path> directories{stage->directory_};
  uint64_t budget = options.max_snapshot_bytes;
  for (const auto& file : stage->manifest_.files) {
    const auto path = stage->directory_ / file.name;
    const auto parent_path = path.parent_path();
    std::filesystem::create_directories(parent_path, ec);
    if (ec) {
      return {};
    }

    auto dir = parent_path;
    while (directories.insert(dir).second) {
      dir = dir.parent_path();
    }

    if (!local_files.Link(file, path, budget)) {
      ec = FetchFile(reader, file.name, path, budget);
      if (ec) {
        return {};
      }
    }
  }

  ec = SaveSnapshotManifest(stage->directory_, stage->manifest_);
  if (!ec) {
    ec = SyncDirectories(directories);
  }

  if (ec) {
    return {};
  }

  stage->state_ = State::kReady;
  return stage;
}

std::error_code StagedSnapshot::Publish() {
  if (state_ != State::kReady) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  const auto storage = directory_.parent_path();
  const detail::File parent(open(storage.c_str(), kReadDirectory));
  if (parent.Get() < 0) {
    return detail::SysError();
  }

  std::optional<PublishedSnapshot> latest;
  if (auto ec = LoadLatestSnapshot(storage, latest)) {
    return ec;
  }

  if (latest && latest->manifest.index >= manifest_.index) {
    return std::make_error_code(std::errc::file_exists);
  }

  const auto index = std::to_string(manifest_.index);
  const auto name = "snapshot_" + std::string(20 - index.size(), '0') + index;
  auto published_path = storage / name;
  if (renameat(parent.Get(), directory_.filename().c_str(), parent.Get(), name.c_str()) < 0) {
    return detail::SysError();
  }

  directory_ = std::move(published_path);
  state_ = State::kPublished;
  return detail::SyncDirectory(parent.Get());
}

}  // namespace quorumkit::braft
