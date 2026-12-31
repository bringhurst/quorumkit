#include "image.hpp"

#include <zlib.h>

#include "../snapshot_index.hpp"
#include "bytes.hpp"

namespace quorumkit::raft::peer {
namespace {

constexpr std::string_view kMagic = "QKRI";
constexpr uint8_t kVersion = 1;

// CRC-32 catches accidental damage. The caller must still authenticate
// the sender and rule out rollback of an intact file.
uint32_t Checksum(std::string_view data) {
  return crc32_z(0, reinterpret_cast<const Bytef*>(data.data()), data.size());
}

bool ValidPosition(LogPosition cut) {
  return cut.term > 0 && cut.term <= INT64_MAX && detail::ValidSnapshotIndex(cut.index);
}

}  // namespace

std::string WriteImage(std::string_view group, std::string_view format, const SnapshotMetadata& snapshot,
                       std::string_view state) {
  if (!ValidName(group) || !ValidName(format) || !ValidPosition(snapshot.position) || state.size() > kSnapshotState ||
      !ValidRoster(snapshot.voters.peers) || !ValidRoster(snapshot.voters.old_peers)) {
    throw InvalidPacket();
  }

  Writer out;
  out.data.append(kMagic);
  out.Byte(kVersion);
  out.Bytes(group);
  out.Bytes(format);
  out.Snapshot(snapshot);
  out.Bytes(state);

  // Use four bytes for the full unsigned checksum. Count accepts only
  // signed lengths, so the upper half of the CRC range would not fit.
  const auto sum = Checksum(out.data);
  for (int shift = 24; shift >= 0; shift -= 8) {
    out.Byte(sum >> shift);
  }
  return std::move(out.data);
}

ImageView ReadImage(std::string_view record) {
  // Check the entire record before allocating voter names. An old or
  // partial generation must never authorize a log edit on recovery.
  if (record.size() < kMagic.size() + 1 + 4 || record.size() > kImage || !record.starts_with(kMagic)) {
    throw InvalidPacket();
  }

  const auto body = record.substr(0, record.size() - 4);
  if (Reader{record.substr(body.size())}.Number(4) != Checksum(body)) {
    throw InvalidPacket();
  }

  Reader input{body.substr(kMagic.size())};
  if (input.Byte() != kVersion) {
    throw InvalidPacket();
  }
  ImageView image{input.Name(), input.Name(), input.Snapshot(), {}};
  const auto size = input.Number(4);
  if (!ValidPosition(image.snapshot.position) || size > kSnapshotState || size != input.data.size()) {
    throw InvalidPacket();
  }

  image.state = input.data;
  return image;
}

bool Matches(const SnapshotMetadata& left, const SnapshotMetadata& right) {
  return left.position.term == right.position.term && left.position.index == right.position.index &&
         left.voters.peers == right.voters.peers && left.voters.old_peers == right.voters.old_peers;
}

}  // namespace quorumkit::raft::peer
