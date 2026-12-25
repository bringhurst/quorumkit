#include "records.hpp"

#include <iterator>
#include <stdexcept>
#include <utility>

#include "adler32.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos {
namespace {

using bytes::InvalidPacket;
using bytes::Reader;
using bytes::Writer;

// Could a delayed promise from yesterday's drawing count in today's vote?
// Check the group, quorum sizes and authenticated peer before reading votes.
// The same header ties a disk image to its one owner.
void Header(Writer& out, const Options& options, std::string_view format) {
  out.Bytes(format);
  out.Bytes(options.group);
  out.Long(options.quorum.size);
  out.Long(options.quorum.prepare_count);
  out.Long(options.quorum.accept_count);
  out.Long(options.peer);
}

void CheckHeader(Reader& in, const Options& options, Peer peer, std::string_view format) {
  if (in.Bytes(format.size()) != format || in.Bytes(kMaxGroupBytes) != options.group ||
      in.Number() != options.quorum.size || in.Number() != options.quorum.prepare_count ||
      in.Number() != options.quorum.accept_count || in.Number() != peer) {
    throw InvalidPacket();
  }
}

void WriteEntry(Writer& out, const Entry& entry) {
  if (const auto* command = std::get_if<std::string>(&entry)) {
    out.Byte(1);
    out.Bytes(*command);
  } else if (const auto* marker = std::get_if<Marker>(&entry)) {
    out.Byte(2);
    out.Long(marker->origin);
  } else {
    out.Byte(0);
  }
}

Entry ReadEntry(Reader& in, Ballot ballot) {
  switch (in.Byte()) {
    case 0:
      return std::monostate{};
    case 1:
      return in.Bytes(kMaxCommandBytes);
    case 2: {
      const auto origin = in.Number();
      if (origin == 0 || origin > ballot) {
        throw InvalidPacket();
      }
      return Marker{origin};
    }
    default:
      throw InvalidPacket();
  }
}

Slot ReadSlot(Reader& in) {
  const auto slot = in.Number();
  if (slot == 0 || slot > kMaxSlots) {
    throw InvalidPacket();
  }
  return slot;
}

void WriteVotes(Writer& out, const Votes& votes, Slot cut = 0) {
  const auto first = cut == 0 ? votes.begin() : votes.upper_bound(cut);
  out.Count(first == votes.begin() ? votes.size() : std::distance(first, votes.end()));
  for (auto current = first; current != votes.end(); ++current) {
    const auto& [slot, vote] = *current;
    out.Long(slot);
    out.Long(vote.ballot);
    WriteEntry(out, vote.entry);
  }
}

Votes ReadVotes(Reader& in, Ballot through, Slot cut = 0) {
  const auto count = in.Number(4);
  if (count > kMaxSlots - cut || count > in.data.size() / 17) {
    throw InvalidPacket();
  }

  Votes votes;
  for (auto remaining = count; remaining > 0; --remaining) {
    const Slot slot = ReadSlot(in);
    const Ballot ballot = in.Number();
    if (slot <= cut || ballot == 0 || ballot > through ||
        !votes.emplace(slot, Vote{ballot, ReadEntry(in, ballot)}).second) {
      throw InvalidPacket();
    }
  }
  return votes;
}

bool ValidGeneration(std::string_view format, uint64_t number, const Checkpoint& checkpoint) {
  return !format.empty() && format.size() <= kMaxFormatBytes && number != 0 && checkpoint.cut <= kMaxSlots &&
         checkpoint.state.size() <= kMaxStateBytes && (checkpoint.cut != 0 || checkpoint.state.empty());
}

}  // namespace

// B promised ballot six while the till was on its way. Store the till
// and B's latest promise in one record. A torn field stops recovery.
std::string EncodeGeneration(const Options& options, std::string_view format, uint64_t number,
                             const Checkpoint& checkpoint, const Disk& disk) {
  if (!ValidGeneration(format, number, checkpoint)) {
    throw std::invalid_argument("Invalid Paxos checkpoint or generation");
  }

  Writer out;
  Header(out, options, "PaxosDisk2");
  out.Bytes(format);
  out.Long(number);
  out.Long(disk.promised);
  out.Long(checkpoint.cut);
  out.Bytes(checkpoint.state);
  WriteVotes(out, disk.accepted, checkpoint.cut);

  out.Count(out.data.size());
  out.Long(bytes::Adler32(out.data));
  return std::move(out.data);
}

Generation RecoverGeneration(const Options& options, std::string_view format, std::string_view image) {
  constexpr size_t kTrailer = 4 + 8;
  if (image.size() < kTrailer || image.size() > kMaxGenerationBytes) {
    throw InvalidPacket();
  }

  // Check the whole generation before allocating the state or vote table.
  const size_t length = image.size() - kTrailer;
  Reader trailer{image.substr(length)};
  if (trailer.Number(4) != length || trailer.Number() != bytes::Adler32(image.substr(0, length + 4))) {
    throw InvalidPacket();
  }

  Reader in{image.substr(0, length)};
  CheckHeader(in, options, options.peer, "PaxosDisk2");
  if (in.Bytes(kMaxFormatBytes) != format) {
    throw InvalidPacket();
  }

  Generation saved;
  saved.number = in.Number();
  saved.suffix.promised = in.Number();
  saved.checkpoint.cut = in.Number();
  saved.checkpoint.state = in.Bytes(kMaxStateBytes);
  if (!ValidGeneration(format, saved.number, saved.checkpoint)) {
    throw InvalidPacket();
  }

  saved.suffix.accepted = ReadVotes(in, saved.suffix.promised, saved.checkpoint.cut);
  in.End();
  return saved;
}

std::string EncodeImage(const Options& options, const Disk& disk) {
  Writer out;
  Header(out, options, "PaxosDisk1");
  out.Long(disk.promised);
  WriteVotes(out, disk.accepted);
  return std::move(out.data);
}

Disk Recover(const Options& options, std::string_view image) {
  if (image.size() > kMaxImageBytes) {
    throw InvalidPacket();
  }

  Reader in{image};
  CheckHeader(in, options, options.peer, "PaxosDisk1");

  Disk disk;
  disk.promised = in.Number();
  disk.accepted = ReadVotes(in, disk.promised);
  in.End();
  return disk;
}

std::string EncodeMessage(const Options& options, const Message& message) {
  Writer out;
  Header(out, options, "Paxos1");
  out.Byte(static_cast<uint8_t>(message.kind));
  out.Long(message.ballot);

  switch (message.kind) {
    case Kind::kPromise:
      WriteVotes(out, message.votes);
      break;
    case Kind::kAccept:
    case Kind::kDecision:
      out.Long(message.slot);
      WriteEntry(out, message.entry);
      break;
    case Kind::kAccepted:
      out.Long(message.slot);
      break;
    case Kind::kPrepare:
    case Kind::kPreempted:
      break;
  }
  return std::move(out.data);
}

std::optional<Message> DecodeMessage(const Options& options, Peer from, std::string_view packet) {
  if (from >= options.quorum.size || from == options.peer || packet.size() > kMaxPacketBytes) {
    return std::nullopt;
  }

  try {
    Reader in{packet};
    CheckHeader(in, options, from, "Paxos1");
    Message message{static_cast<Kind>(in.Byte()), in.Number()};
    if (message.ballot == 0) {
      return std::nullopt;
    }

    // Peer i owns ballots i + 1, i + 1 + size, ... . An acceptor sends
    // its replies back to that owner. A preemption carries the higher floor.
    const Peer owner = (message.ballot - 1) % options.quorum.size;
    switch (message.kind) {
      case Kind::kPrepare:
      case Kind::kAccept:
      case Kind::kDecision:
        if (owner != from) {
          return std::nullopt;
        }
        if (message.kind != Kind::kPrepare) {
          message.slot = ReadSlot(in);
          message.entry = ReadEntry(in, message.ballot);
        }
        break;
      case Kind::kPromise:
      case Kind::kAccepted:
        if (owner != options.peer) {
          return std::nullopt;
        }
        if (message.kind == Kind::kPromise) {
          message.votes = ReadVotes(in, message.ballot - 1);
        } else {
          message.slot = ReadSlot(in);
        }
        break;
      case Kind::kPreempted:
        break;
      default:
        return std::nullopt;
    }

    in.End();
    return message;
  } catch (const InvalidPacket&) {
    return std::nullopt;
  }
}

}  // namespace quorumkit::paxos
