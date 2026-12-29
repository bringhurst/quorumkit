#include "transfer.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "adler32.hpp"
#include "record_header.hpp"

namespace quorumkit::paxos {
namespace {

// A read of an empty checkpoint takes one request and one empty reply. All
// other pages have a fixed size except the last. Check the offset before
// subtracting it from the length.
bool Valid(CopyId id) {
  return id.ballot != 0 && id.generation != 0 && id.cut != 0 && id.cut <= kLastSlot && id.size <= kMaxStateBytes;
}

bool Valid(Fetch request) {
  const auto size = request.copy.size;
  return Valid(request.copy) && request.offset % kChunkBytes == 0 &&
         (request.offset < size || (size == 0 && request.offset == 0));
}

uint32_t Length(Fetch request) { return std::min(kChunkBytes, request.copy.size - request.offset); }

void WriteRequest(bytes::Writer& out, Fetch request) {
  const auto& id = request.copy;
  out.Long(id.source);
  out.Long(id.ballot);
  out.Long(id.generation);
  out.Long(id.cut);
  out.Count(id.size);
  out.Long(id.checksum);
  out.Count(request.offset);
}

Fetch ReadRequest(bytes::Reader& in) {
  const auto source = in.Number();
  const auto ballot = in.Number();
  const auto generation = in.Number();
  const auto cut = in.Number();
  const auto size = static_cast<uint32_t>(in.Number(4));
  const auto checksum = in.Number();
  if (checksum > UINT32_MAX) {
    throw bytes::InvalidPacket();
  }

  const CopyId id{source, ballot, generation, cut, size, static_cast<uint32_t>(checksum)};
  return {id, static_cast<uint32_t>(in.Number(4))};
}

}  // namespace

std::string EncodeTransfer(const Group& options, std::string_view format, const Transfer& value) {
  bytes::Writer out;
  Header(out, options, "PaxosCopy1");
  out.Bytes(format);
  if (const auto* fetch = std::get_if<Fetch>(&value)) {
    out.Byte(0);
    WriteRequest(out, *fetch);
  } else {
    const auto& chunk = std::get<Chunk>(value);
    out.Byte(1);
    WriteRequest(out, chunk.request);
    out.Bytes(chunk.bytes);
  }
  return std::move(out.data);
}

std::optional<Transfer> DecodeTransfer(const Group& options, std::string_view format, Peer from,
                                       std::string_view packet) {
  // Two names, the fixed header, request and one page.
  constexpr size_t kMaxTransfer = kMaxGroupBytes + kMaxFormatBytes + 128 + kChunkBytes;
  if (from == options.peer || from >= options.size || format.empty() ||
      packet.size() > kMaxTransfer + options.overhead) {
    return std::nullopt;
  }

  try {
    bytes::Reader in{packet};
    CheckHeader(in, options, from, "PaxosCopy1");
    if (in.Bytes(kMaxFormatBytes) != format) {
      return std::nullopt;
    }

    const auto kind = in.Byte();
    const auto request = ReadRequest(in);
    if (!Valid(request)) {
      return std::nullopt;
    }

    // During takeover the ballot owner fetches a promised copy. During
    // catch-up the owner serves its checkpoint to a learner.
    const auto owner = quorumkit_paxos_ballot_owner(options.size, request.copy.ballot);
    if (owner != from && owner != options.peer) {
      return std::nullopt;
    }
    if (kind == 0 && request.copy.source == options.peer) {
      in.End();
      return request;
    }
    if (kind != 1 || from != request.copy.source) {
      return std::nullopt;
    }

    auto data = in.Bytes(Length(request));
    in.End();
    if (data.size() != Length(request)) {
      return std::nullopt;
    }
    return Chunk{request, std::move(data)};
  } catch (const bytes::InvalidPacket&) {
    return std::nullopt;
  }
}

Frozen::Frozen(Checkpoint checkpoint) : copy_(std::make_shared<const Checkpoint>(std::move(checkpoint))) {
  if (copy_->state.size() > kMaxStateBytes) {
    throw std::invalid_argument("Checkpoint too large");
  }

  checksum_ = bytes::Adler32(copy_->state);
}

Pinned::Pinned(Peer source, Ballot ballot, uint64_t generation, const Frozen& checkpoint)
    : id_{source,
          ballot,
          generation,
          checkpoint.Cut(),
          static_cast<uint32_t>(checkpoint.Get().state.size()),
          checkpoint.Checksum()},
      checkpoint_(checkpoint) {
  if (!Valid(id_)) {
    throw std::invalid_argument("Invalid checkpoint identity");
  }
}

std::optional<Chunk> Pinned::Read(Fetch request) const {
  if (request.copy != id_ || !Valid(request)) {
    return std::nullopt;
  }

  return Chunk{request, checkpoint_.Get().state.substr(request.offset, Length(request))};
}

Download::Download(CopyId copy) : id_(copy) {
  if (!Valid(id_)) {
    throw std::invalid_argument("Invalid checkpoint identity");
  }
  bytes_.reserve(id_.size);
}

std::optional<Fetch> Download::Next() const {
  if (done_) {
    return std::nullopt;
  }
  return Fetch{id_, static_cast<uint32_t>(bytes_.size())};
}

std::optional<Checkpoint> Download::Receive(const Chunk& chunk) {
  if (Next() != chunk.request || chunk.bytes.size() != Length(chunk.request)) {
    return std::nullopt;
  }

  bytes_.append(chunk.bytes);
  if (bytes_.size() != id_.size) {
    return std::nullopt;
  }
  if (bytes::Adler32(bytes_) != id_.checksum) {
    bytes_.clear();
    return std::nullopt;
  }

  done_ = true;
  return Checkpoint{id_.cut, std::move(bytes_)};
}

}  // namespace quorumkit::paxos
