#include "batch.hpp"

#include <stdexcept>
#include <utility>

#include "adler32.hpp"
#include "entry.hpp"
#include "record_header.hpp"

namespace quorumkit::paxos::journal {
namespace {

// What survives if B fails halfway through a takeover? The store must
// publish a whole batch. Check the length and checksum before reading
// even the first vote. See Paxos Made Simple, sections 2.5 and 3.
using bytes::InvalidPacket;
using bytes::Reader;
using bytes::Writer;

Writer Begin(const Group& group, Revision revision, size_t count, Ballot ballot) {
  if (!revision.base || revision.sequence <= revision.base || revision.sequence - revision.base > kMaxBatches ||
      !ballot) {
    throw std::invalid_argument("Invalid Paxos batch number or ballot");
  }

  Writer out;
  out.Count(0);  // Fill in the length once we know the size of each order.
  Header(out, group, kVersion);
  out.Bytes(group.Format());
  out.Long(revision.base);
  out.Long(revision.sequence);
  out.Count(count);
  out.Long(ballot);
  return out;
}

std::string Finish(Writer out) {
  Writer length;
  length.Count(out.data.size() + 8);
  out.data.replace(0, 4, length.data);
  out.Long(bytes::Adler32(out.data));
  return std::move(out.data);
}

Reader Take(Reader& segment) {
  const auto frame = segment.data;
  const size_t length = segment.Number(4);
  if (length < 4 + 8 || length > kMaxBatchBytes || length > frame.size()) {
    throw InvalidPacket();
  }

  Reader checksum{frame.substr(length - 8, 8)};
  if (checksum.Number() != bytes::Adler32(frame.substr(0, length - 8))) {
    throw InvalidPacket();
  }

  segment.data = frame.substr(length);
  return {frame.substr(4, length - 4 - 8)};
}

void Apply(Reader in, const Group& group, Revision revision, Generation& saved) {
  CheckHeader(in, group, group.peer, kVersion);
  if (in.Bytes(kMaxFormatBytes) != group.Format() || in.Number() != revision.base || in.Number() != revision.sequence) {
    throw InvalidPacket();
  }

  const auto count = in.Number(4);
  const auto ballot = in.Number();
  auto& disk = saved.suffix;

  if (!count) {
    in.End();
    if (!quorumkit_paxos_prepare(disk.promised, ballot)) {
      throw InvalidPacket();
    }

    disk.promised = ballot;
    return;
  }

  // Every slot needs at least a number and a tag. A retry can answer
  // from the old vote. It cannot account for a new record on disk.
  if (count > kMaxSlots || count > in.data.size() / 9) {
    throw InvalidPacket();
  }

  Slot previous = 0;
  for (size_t i = 0; i < count; ++i) {
    const Slot slot = in.Number();
    if (i != 0 && slot != previous + 1) {
      throw InvalidPacket();
    }

    auto entry = ReadEntry(in, ballot);
    if (CheckVote(disk, saved.checkpoint.cut, slot, ballot, entry) != QUORUMKIT_PAXOS_SAVE) {
      throw InvalidPacket();
    }

    disk.promised = ballot;
    disk.accepted.insert_or_assign(slot, Vote{ballot, std::move(entry)});
    previous = slot;
  }
  in.End();
}

}  // namespace

std::string EncodePromise(const Group& group, Revision revision, Ballot ballot) {
  return Finish(Begin(group, revision, 0, ballot));
}

std::string EncodeVotes(const Group& group, Revision revision, const Disk& disk, Slot first, Slot last) {
  if (!first || first > last || last > kLastSlot || last - first >= kMaxSlots) {
    throw std::invalid_argument("Invalid Paxos vote range");
  }

  auto out = Begin(group, revision, last - first + 1, disk.promised);
  auto vote = disk.accepted.lower_bound(first);
  for (Slot slot = first; slot <= last; ++slot, ++vote) {
    if (vote == disk.accepted.end() || vote->first != slot || vote->second.ballot != disk.promised) {
      throw std::invalid_argument("Missing Paxos vote in this ballot");
    }

    const auto& entry = vote->second.entry;
    const auto* command = std::get_if<std::string>(&entry);
    const auto* marker = std::get_if<Marker>(&entry);
    if ((command && command->size() > kMaxCommandBytes) ||
        (marker && (!marker->origin || marker->origin > disk.promised))) {
      throw std::invalid_argument("Invalid Paxos entry");
    }

    out.Long(slot);
    WriteEntry(out, entry);
  }

  return Finish(std::move(out));
}

Generation Replay(const Group& group, Generation base, uint64_t sequence, std::string_view segment) {
  if (!base.number || sequence < base.number || sequence - base.number > kMaxBatches ||
      segment.size() > kMaxSegmentBytes) {
    throw InvalidPacket();
  }

  Reader in{segment};
  Revision revision{base.number, base.number};
  while (revision.sequence < sequence) {
    ++revision.sequence;
    Apply(Take(in), group, revision, base);
  }
  in.End();

  base.number = sequence;
  return base;
}

}  // namespace quorumkit::paxos::journal
