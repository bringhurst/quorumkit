#include "quorumkit/braft/snapshot_download.hpp"

#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <set>
#include <utility>

#include "file.hpp"
#include "quorumkit/braft/file_pieces.hpp"
#include "snapshot_transfer.pb.h"

namespace quorumkit::braft {
namespace {

namespace wire = compat::wire;

constexpr int kReadDirectory = O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW;
constexpr std::size_t kMaxReplyBody = 4096;

std::error_code BadReply() { return std::make_error_code(std::errc::illegal_byte_sequence); }

std::error_code FetchChunk(const StagedSnapshot::Fetch& fetch, int64_t reader_id, const std::string& name,
                           uint64_t offset, std::size_t count, RpcPacket& packet, uint64_t& size, bool& eof) {
  wire::GetFileRequest request;
  request.set_reader_id(reader_id);
  request.set_filename(name);
  request.set_offset(static_cast<int64_t>(offset));
  request.set_count(static_cast<int64_t>(count));
  request.set_read_partly(true);

  RpcPacket call;
  if (!request.SerializeToString(&call.body)) {
    return std::make_error_code(std::errc::io_error);
  }

  if (auto ec = fetch(call, packet)) {
    return ec;
  }

  wire::GetFileResponse reply;
  if (packet.body.size() > kMaxReplyBody || !reply.ParseFromString(packet.body) || !reply.has_read_size() ||
      reply.read_size() < 0 || (reply.read_size() == 0 && !reply.eof())) {
    return BadReply();
  }

  size = static_cast<uint64_t>(reply.read_size());
  eof = reply.eof();
  // Each nonempty piece adds a 12-byte header. Check the reply size before
  // allocating the piece list.
  if (size <= std::numeric_limits<uint64_t>::max() / 13 && packet.attachment.size() > 13 * size) {
    return BadReply();
  }

  return {};
}

std::error_code FetchManifest(const StagedSnapshot::Fetch& fetch, int64_t reader_id, std::size_t chunk_bytes,
                              const SnapshotManifest& expected, SnapshotManifest& manifest) {
  RpcPacket packet;
  uint64_t size;
  bool eof;
  if (auto ec = FetchChunk(fetch, reader_id, "__raft_snapshot_meta", 0, chunk_bytes, packet, size, eof)) {
    return ec;
  }

  // braft sends its whole manifest even when it exceeds the byte count in
  // the request. A manifest cannot contain sparse holes.
  if (!eof || size == 0 || size > kMaxSnapshotManifestBytes) {
    return BadReply();
  }

  std::vector<FilePiece> pieces;
  if (auto ec = DecodeFilePieces(packet.attachment, 0, size, pieces)) {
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

  if (auto ec = DecodeRemoteSnapshotManifest(payload, manifest)) {
    return ec;
  }

  if (manifest.index != expected.index || manifest.term != expected.term ||
      !std::is_permutation(manifest.peers.begin(), manifest.peers.end(), expected.peers.begin(),
                           expected.peers.end()) ||
      !std::is_permutation(manifest.old_peers.begin(), manifest.old_peers.end(), expected.old_peers.begin(),
                           expected.old_peers.end())) {
    return BadReply();
  }

  return {};
}

std::error_code FetchFile(const StagedSnapshot::Fetch& fetch, int64_t reader_id, std::size_t chunk_bytes,
                          const std::string& name, const std::filesystem::path& path, uint64_t& budget) {
  const detail::File file(open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
  if (file.Get() < 0) {
    return detail::SysError();
  }

  uint64_t offset = 0;
  bool eof = false;
  while (!eof) {
    RpcPacket packet;
    uint64_t size;
    if (auto ec = FetchChunk(fetch, reader_id, name, offset, chunk_bytes, packet, size, eof)) {
      return ec;
    }

    if (size > chunk_bytes) {
      return BadReply();
    }

    if (size > budget || size > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) - offset) {
      return std::make_error_code(std::errc::file_too_large);
    }

    std::vector<FilePiece> pieces;
    if (auto ec = DecodeFilePieces(packet.attachment, offset, size, pieces)) {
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

}  // namespace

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

StagedSnapshot::StagedSnapshot(std::filesystem::path directory, SnapshotManifest manifest)
    : directory_(std::move(directory)), manifest_(std::move(manifest)) {}

StagedSnapshot::~StagedSnapshot() {
  if (!published_) {
    std::error_code ignored;
    std::filesystem::remove_all(directory_, ignored);
  }
}

std::unique_ptr<StagedSnapshot> StagedSnapshot::Download(const std::filesystem::path& storage,
                                                         const SnapshotManifest& expected, int64_t reader_id,
                                                         SnapshotDownloadOptions options, const Fetch& fetch,
                                                         std::error_code& ec) {
  if (!fetch || reader_id == 0 || options.chunk_bytes == 0 || options.chunk_bytes > kMaxSnapshotManifestBytes ||
      expected.index <= 0 || expected.term <= 0) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }

  const detail::File parent(open(storage.c_str(), kReadDirectory));
  if (parent.Get() < 0) {
    ec = detail::SysError();
    return {};
  }

  SnapshotManifest manifest;
  ec = FetchManifest(fetch, reader_id, options.chunk_bytes, expected, manifest);
  if (ec) {
    return {};
  }

  auto temporary = (storage / "download.XXXXXX").string();
  if (!mkdtemp(temporary.data())) {
    ec = detail::SysError();
    return {};
  }

  auto stage = std::unique_ptr<StagedSnapshot>(new StagedSnapshot(std::move(temporary), std::move(manifest)));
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

    ec = FetchFile(fetch, reader_id, options.chunk_bytes, file.name, path, budget);
    if (ec) {
      return {};
    }
  }

  ec = SaveSnapshotManifest(stage->directory_, stage->manifest_);
  if (!ec) {
    ec = SyncDirectories(directories);
  }

  return ec ? nullptr : std::move(stage);
}

std::error_code StagedSnapshot::Publish() {
  if (published_) {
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
  published_ = true;
  return detail::SyncDirectory(parent.Get());
}

}  // namespace quorumkit::braft
