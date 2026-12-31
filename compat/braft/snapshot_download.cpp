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

#include "snapshot_cursor.hpp"
#include "snapshot_names.hpp"
#include "snapshot_payload.hpp"
#include "storage/file.hpp"

namespace quorumkit::braft {
namespace {

constexpr int kReadDirectory = O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW;
constexpr std::string_view kStagePrefix = "stage.";
constexpr std::string_view kStageSuffix = "XXXXXX";

}  // namespace

class detail::SnapshotCursor::LocalFiles final {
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

namespace {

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
    if (!detail::ValidSnapshotPayloadName(file.name) || file.source == FileSource::kReference ||
        !names.insert(file.name).second) {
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
  // An I/O error can leave either name. Leave cleanup to the next
  // owner after it has locked and synced the snapshot directory.
  if (Publication() == SnapshotPublication::kUnchanged) {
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
  detail::SnapshotCursor cursor(storage, expected, reader_id, std::move(options));
  while (cursor.Next() != detail::SnapshotCursor::Phase::kReady) {
    ec = cursor.Step(fetch, retry);
    if (ec) {
      return {};
    }
  }
  return cursor.Take();
}

namespace detail {

SnapshotCursor::SnapshotCursor(std::filesystem::path storage, const SnapshotManifest* expected, int64_t reader_id,
                               SnapshotDownloadOptions options)
    : storage_(std::move(storage)),
      reader_id_(reader_id),
      options_(std::move(options)),
      remaining_(options_.max_snapshot_bytes) {
  // A scheduled transfer can outlive the offer. Only the source
  // manifest names the payload files to fetch.
  if (expected) {
    expected_ = SnapshotManifest{expected->index, expected->term, expected->peers, expected->old_peers, {}};
  }
}

SnapshotCursor::~SnapshotCursor() = default;

std::error_code SnapshotCursor::Manifest(const SnapshotChunks& reader) {
  if (reader_id_ == 0 || options_.chunk_bytes == 0 || options_.chunk_bytes > kMaxSnapshotManifestBytes ||
      (expected_ && (expected_->index <= 0 || expected_->term <= 0))) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  SnapshotManifest manifest;
  if (auto ec = reader.ReadManifest(manifest)) {
    return ec;
  }
  if (expected_ && !SameSnapshotMetadata(manifest, *expected_)) {
    return std::make_error_code(std::errc::illegal_byte_sequence);
  }

  std::error_code ec;
  stage_ = StagedSnapshot::BeginLocal(storage_, ec);
  if (!stage_) {
    return ec;
  }

  stage_->manifest_ = std::move(manifest);
  directories_.insert(stage_->directory_);
  if (options_.reuse_local_files) {
    local_ = std::make_unique<LocalFiles>();
    local_->Open(storage_);
  }
  NextFile();
  return {};
}

void SnapshotCursor::NextFile() {
  position_ = {};
  phase_ = file_ == stage_->manifest_.files.size() ? Phase::kSeal : Phase::kOpen;
}

std::error_code SnapshotCursor::Open() {
  const auto& file = stage_->manifest_.files[file_];
  const auto path = stage_->directory_ / file.name;
  auto dir = path.parent_path();
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (ec) {
    return ec;
  }

  // The set already includes the stage root. Remember every new
  // directory so the seal syncs each child before its parent.
  while (directories_.insert(dir).second) {
    dir = dir.parent_path();
  }
  if (local_ && local_->Link(file, path, remaining_)) {
    ++file_;
    NextFile();
    return {};
  }

  output_ = File(open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
  if (output_.Get() < 0) {
    return SysError();
  }
  phase_ = Phase::kRange;
  return {};
}

std::error_code SnapshotCursor::Range(const SnapshotChunks& reader) {
  const auto limit = std::min(remaining_, static_cast<uint64_t>(std::numeric_limits<off_t>::max()));
  const auto write = [&](FilePiece piece) {
    return WriteAt(output_.Get(), static_cast<off_t>(piece.offset), {piece.data.data(), piece.data.size()});
  };
  if (auto ec = reader.ReadRange(stage_->manifest_.files[file_].name, limit, write, position_)) {
    return ec;
  }
  if (position_.eof) {
    phase_ = Phase::kClose;
  }
  return {};
}

std::error_code SnapshotCursor::Close() {
  // Holes can extend past the last piece in the reply. Charge the full
  // logical length once when the receiver closes this file.
  if (ftruncate(output_.Get(), static_cast<off_t>(position_.offset)) < 0) {
    return SysError();
  }
  if (auto ec = SyncFile(output_.Get())) {
    return ec;
  }
  // A delayed write error can still arrive on close. Never mark that
  // file complete or let the manifest name it in a published image.
  if (auto ec = output_.CloseWriter()) {
    return ec;
  }

  remaining_ -= position_.offset;
  ++file_;
  NextFile();
  return {};
}

std::error_code SnapshotCursor::Seal() {
  if (auto ec = SaveSnapshotManifest(stage_->directory_, stage_->manifest_)) {
    return ec;
  }
  if (auto ec = SyncDirectories(directories_)) {
    return ec;
  }

  stage_->state_ = StagedSnapshot::State::kReady;
  phase_ = Phase::kReady;
  local_.reset();
  return {};
}

std::error_code SnapshotCursor::Step(const StagedSnapshot::Fetch& fetch, const StagedSnapshot::WaitForRetry& retry) {
  const SnapshotChunks reader(reader_id_, options_, fetch, retry);
  std::error_code error;
  switch (phase_) {
    case Phase::kManifest:
    case Phase::kRange:
      if (!fetch) {
        error = std::make_error_code(std::errc::invalid_argument);
      } else {
        error = phase_ == Phase::kManifest ? Manifest(reader) : Range(reader);
        if (error == std::errc::resource_unavailable_try_again) {
          return error;
        }
      }
      break;
    case Phase::kOpen:
      error = Open();
      break;
    case Phase::kClose:
      error = Close();
      break;
    case Phase::kSeal:
      error = Seal();
      break;
    default:
      return std::make_error_code(std::errc::operation_not_permitted);
  }

  if (error) {
    phase_ = Phase::kFailed;
    output_ = File(-1);
    local_.reset();
    stage_.reset();
  }
  return error;
}

std::unique_ptr<StagedSnapshot> SnapshotCursor::Take() {
  if (phase_ != Phase::kReady) {
    return {};
  }
  phase_ = Phase::kTaken;
  return std::move(stage_);
}

}  // namespace detail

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
  const auto source = directory_.filename();
  if (renameat(parent.Get(), source.c_str(), parent.Get(), name.c_str()) < 0) {
    // POSIX leaves the destination unspecified on EIO. Do not let a
    // second Publish retry a stage that may already have moved.
    const auto error = detail::SysError();
    if (error == std::errc::io_error) state_ = State::kUncertain;
    return error;
  }

  state_ = State::kUncertain;
  directory_ = std::move(published_path);
  if (auto error = detail::SyncDirectory(parent.Get())) return error;

  state_ = State::kPublished;
  return {};
}

}  // namespace quorumkit::braft
