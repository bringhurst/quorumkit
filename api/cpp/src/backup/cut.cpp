// Does slot 2 cover index 1? Only the enrollment tells the worker
// which kind of position a receipt can advance. Keep the same tag and
// coverage fields on the protected manifest and the operator's copy.
#include <cstring>
#include <stdexcept>

#include "../raft/snapshot_index.hpp"
#include "quorumkit/paxos/driver.hpp"
#include "record.hpp"

namespace quorumkit::backup {

uint64_t Plan::Through() const {
  if (const auto* log = std::get_if<raft::LogPosition>(&cut)) return log->index;
  if (const auto* files = std::get_if<FileCut>(&cut)) return files->index;
  return std::get<CheckpointCut>(cut).slot;
}

void Plan::Check() const {
  ValidateKey({source.instance, source.job, {}}, 0);
  if (!raft::peer::ValidName(source.group) || !raft::peer::ValidName(source.format) ||
      !raft::peer::ValidName(key_reference) || Through() < source.minimum || !image_bytes) {
    throw std::invalid_argument("Invalid archive selection");
  }

  if (const auto* log = std::get_if<raft::LogPosition>(&cut)) {
    if (!log->term || !raft::detail::ValidSnapshotIndex(log->index) || image_bytes > raft::peer::kImage) {
      throw std::invalid_argument("Invalid Raft archive cut");
    }
    return;
  }

  if (const auto* files = std::get_if<FileCut>(&cut)) {
    if (!files->term || files->term > INT64_MAX || !raft::detail::ValidSnapshotIndex(files->index) ||
        files->files > 4096 || files->payload_bytes > kFilePayload || files->payload_bytes >= image_bytes ||
        image_bytes - files->payload_bytes > kFileMapping) {
      throw std::invalid_argument("Invalid braft archive cut");
    }
    return;
  }

  // The final legal Paxos slot can be checkpointed. A portable book
  // needs space for both policy tables, names, framing and checksum.
  static_assert(kCheckpointRecord == paxos::kMaxStateBytes + 2048);
  const auto& book = std::get<CheckpointCut>(cut);
  if (!book.results_from || book.results_from > book.slot || book.slot > paxos::kLastSlot ||
      image_bytes > kCheckpointRecord) {
    throw std::invalid_argument("Invalid Paxos archive cut");
  }
}

namespace detail {

void WriteDigest(bytes::Writer& out, const Digest& value) {
  out.data.append(reinterpret_cast<const char*>(value.data()), value.size());
}

Digest ReadDigest(bytes::Reader& in) {
  Digest value;
  if (in.data.size() < value.size()) throw bytes::InvalidPacket();
  std::memcpy(value.data(), in.data.data(), value.size());
  in.data.remove_prefix(value.size());
  return value;
}

std::string_view Protocol(const Cut& cut) {
  if (std::holds_alternative<raft::LogPosition>(cut)) return "native-raft";
  return std::holds_alternative<FileCut>(cut) ? "braft-files" : "direct-paxos";
}

void WriteCut(raft::peer::Writer& out, const Cut& cut) {
  if (const auto* log = std::get_if<raft::LogPosition>(&cut)) {
    out.Position(*log);
    return;
  }

  if (const auto* files = std::get_if<FileCut>(&cut)) {
    out.Long(files->term);
    out.Long(files->index);
    out.Long(files->payload_bytes);
    out.Count(files->files);
    WriteDigest(out, files->mapping);
    return;
  }

  const auto& book = std::get<CheckpointCut>(cut);
  out.Long(book.slot);
  out.Long(book.results_from);
  WriteDigest(out, book.policy);
}

Cut ReadCut(raft::peer::Reader& in, std::string_view protocol) {
  if (protocol == "native-raft") return in.Position();
  if (protocol == "braft-files") {
    return FileCut{in.Number(), in.Number(), in.Number(), static_cast<uint32_t>(in.Number(4)), ReadDigest(in)};
  }
  if (protocol != "direct-paxos") throw raft::peer::InvalidPacket();
  return CheckpointCut{in.Number(), in.Number(), ReadDigest(in)};
}

}  // namespace detail
}  // namespace quorumkit::backup
