#include "snapshot_chunks.hpp"

#include <algorithm>
#include <limits>
#include <utility>

#include "snapshot_budget.hpp"
#include "snapshot_transfer.pb.h"

namespace quorumkit::braft::detail {
namespace {

constexpr std::size_t kMaxReplyBody = 4096;
constexpr char kSnapshotMeta[] = "__raft_snapshot_meta";

std::error_code BadReply() { return std::make_error_code(std::errc::illegal_byte_sequence); }

}  // namespace

std::error_code SnapshotChunks::Read(const std::string& name, uint64_t offset, Chunk& chunk) const {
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

std::error_code SnapshotChunks::ReadOnce(const std::string& name, uint64_t offset, Chunk& chunk) const {
  const bool manifest = name == kSnapshotMeta;
  SnapshotBudget budget(manifest ? nullptr : options_.rate_limit.get(), options_.chunk_bytes);
  const auto count = budget.Available();
  if (count == 0) {
    return std::make_error_code(std::errc::resource_unavailable_try_again);
  }

  compat::wire::GetFileRequest request;
  request.set_reader_id(reader_id_);
  request.set_filename(name);
  request.set_offset(static_cast<int64_t>(offset));
  request.set_count(static_cast<int64_t>(count));
  request.set_read_partly(read_partly_);

  RpcPacket call;
  if (!request.SerializeToString(&call.body)) {
    return std::make_error_code(std::errc::io_error);
  }

  RpcPacket packet;
  if (auto ec = fetch_(call, packet)) {
    return ec;
  }

  budget.Consume(std::min(count, packet.attachment.size()));
  compat::wire::GetFileResponse reply;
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

std::error_code SnapshotChunks::ReadManifest(SnapshotManifest& manifest) const {
  Chunk chunk;
  if (auto ec = Read(kSnapshotMeta, 0, chunk)) {
    return ec;
  }

  const auto size = chunk.size;
  // Stock braft sends its whole manifest even when it exceeds the byte
  // count in the request. A manifest cannot contain sparse holes.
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

std::error_code SnapshotChunks::ReadFile(const std::string& name, uint64_t limit, const Write& write,
                                         uint64_t& size) const {
  limit = std::min(limit, static_cast<uint64_t>(std::numeric_limits<int64_t>::max()));
  uint64_t offset = 0;
  std::vector<FilePiece> pieces;
  for (;;) {
    Chunk chunk;
    if (auto ec = Read(name, offset, chunk)) {
      return ec;
    }

    if (chunk.size > limit - offset) {
      return std::make_error_code(std::errc::file_too_large);
    }

    if (auto ec = DecodeFilePieces(chunk.packet.attachment, offset, chunk.size, pieces)) {
      return ec;
    }

    for (auto piece : pieces) {
      if (auto ec = write(piece)) {
        return ec;
      }
    }

    offset += chunk.size;
    if (chunk.eof) {
      size = offset;
      return {};
    }
  }
}

}  // namespace quorumkit::braft::detail
