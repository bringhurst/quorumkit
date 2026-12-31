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

std::string_view Protocol(const Cut& cut) {
  return std::holds_alternative<raft::LogPosition>(cut) ? "native-raft" : "direct-paxos";
}

void WriteCut(raft::peer::Writer& out, const Cut& cut) {
  if (const auto* log = std::get_if<raft::LogPosition>(&cut)) {
    out.Position(*log);
    return;
  }
  const auto& book = std::get<CheckpointCut>(cut);
  out.Long(book.slot);
  out.Long(book.results_from);
  out.data.append(reinterpret_cast<const char*>(book.policy.data()), book.policy.size());
}

Cut ReadCut(raft::peer::Reader& in, std::string_view protocol) {
  if (protocol == "native-raft") return in.Position();
  if (protocol != "direct-paxos") throw raft::peer::InvalidPacket();

  CheckpointCut book{in.Number(), in.Number(), {}};
  if (in.data.size() < book.policy.size()) throw raft::peer::InvalidPacket();
  std::memcpy(book.policy.data(), in.data.data(), book.policy.size());
  in.data.remove_prefix(book.policy.size());
  return book;
}

}  // namespace detail
}  // namespace quorumkit::backup
