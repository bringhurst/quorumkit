#include "records.hpp"

#include <iterator>
#include <stdexcept>
#include <utility>

#include "adler32.hpp"
#include "record_header.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos {
namespace {

using bytes::InvalidPacket;
using bytes::Reader;
using bytes::Writer;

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

Slot ReadSlot(Reader& in, Slot last) {
  const auto slot = in.Number();
  if (slot == 0 || slot > last) {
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

Votes ReadVotes(Reader& in, Ballot through, Slot cut = 0, Slot limit = kMaxSlots, Slot after = 0) {
  const Slot first = after == 0 ? cut : after;
  const Slot last = LastOpenSlot(cut);
  const auto count = in.Number(4);
  if (first > last || count > limit || count > last - first || count > in.data.size() / 17) {
    throw InvalidPacket();
  }

  Votes votes;
  for (auto remaining = count; remaining > 0; --remaining) {
    const Slot slot = ReadSlot(in, last);
    const Ballot ballot = in.Number();
    if (slot <= first || ballot == 0 || ballot > through ||
        !votes.emplace(slot, Vote{ballot, ReadEntry(in, ballot)}).second) {
      throw InvalidPacket();
    }
  }
  return votes;
}

void WriteCopy(Writer& out, const std::optional<CopyId>& copy) {
  out.Long(copy ? copy->cut : 0);
  if (copy) {
    out.Long(copy->generation);
    out.Count(copy->size);
    out.Long(copy->checksum);
  }
}

// Does an empty vote table leave slot one open? Read the cut first.
// A positive cut names a copy at the peer that sent the promise.
std::optional<CopyId> ReadCopy(Reader& in, Peer from, Ballot ballot) {
  const auto cut = in.Number();
  if (cut == 0) {
    return std::nullopt;
  }

  const auto generation = in.Number();
  const auto size = in.Number(4);
  const auto checksum = in.Number();
  if (cut > kLastSlot || generation == 0 || size > kMaxStateBytes || checksum > UINT32_MAX) {
    throw InvalidPacket();
  }

  return CopyId{from, ballot, generation, cut, static_cast<uint32_t>(size), static_cast<uint32_t>(checksum)};
}

// A partial reply must name a later vote. That vote may be the only
// evidence for a chosen order. Never treat a short page as the end.
void ReadPromise(Reader& in, Message& message, Peer from, bool compact) {
  if (!compact) {
    if (message.kind == Kind::kVotePage) {
      throw InvalidPacket();
    }
    message.votes = ReadVotes(in, message.ballot - 1);
    return;
  }

  message.copy = ReadCopy(in, from, message.ballot);
  const Slot cut = message.copy ? message.copy->cut : 0;
  if (message.kind == Kind::kPromise) {
    message.votes = ReadVotes(in, message.ballot - 1, cut, kSendWindow);
    return;
  }

  message.slot = in.Number();
  message.last = ReadSlot(in, LastOpenSlot(cut));
  if (message.slot >= message.last || (message.slot != 0 && message.slot <= cut)) {
    throw InvalidPacket();
  }

  message.votes = ReadVotes(in, message.ballot - 1, cut, kSendWindow, message.slot);
  if (message.votes.empty() || message.votes.rbegin()->first > message.last ||
      (message.votes.rbegin()->first < message.last && message.votes.size() != kSendWindow)) {
    throw InvalidPacket();
  }
}

bool ValidGeneration(std::string_view format, uint64_t number, const Checkpoint& checkpoint) {
  return !format.empty() && format.size() <= kMaxFormatBytes && number != 0 && checkpoint.cut <= kLastSlot &&
         checkpoint.state.size() <= kMaxStateBytes && (checkpoint.cut != 0 || checkpoint.state.empty());
}

}  // namespace

// B promised ballot six while the till was on its way. Store the till
// and B's latest promise in one record. A torn field stops recovery.
std::string EncodeGeneration(const Group& options, std::string_view format, uint64_t number,
                             const Checkpoint& checkpoint, const Disk& disk) {
  if (!ValidGeneration(format, number, checkpoint) ||
      (!disk.accepted.empty() && disk.accepted.rbegin()->first > LastOpenSlot(checkpoint.cut))) {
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

Generation RecoverGeneration(const Group& options, std::string_view format, std::string_view image) {
  constexpr size_t kTrailer = 4 + 8;
  if (image.size() < kTrailer || image.size() > kMaxGenerationBytes + options.overhead) {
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

std::string EncodeImage(const Group& options, const Disk& disk) {
  Writer out;
  Header(out, options, "PaxosDisk1");
  out.Long(disk.promised);
  WriteVotes(out, disk.accepted);
  return std::move(out.data);
}

Disk Recover(const Group& options, std::string_view image) {
  if (image.size() > kMaxImageBytes + options.overhead) {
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

std::string EncodeMessage(const Group& options, const Message& message, std::string_view format) {
  Writer out;
  if (format.empty()) {
    Header(out, options, "Paxos1");
  } else {
    Header(out, options, "Paxos2");
    out.Bytes(format);
  }
  out.Byte(static_cast<uint8_t>(message.kind));
  out.Long(message.ballot);

  switch (message.kind) {
    case Kind::kPromise:
    case Kind::kVotePage:
      if (!format.empty()) {
        WriteCopy(out, message.copy);
      }
      if (message.kind == Kind::kVotePage) {
        out.Long(message.slot);
        out.Long(message.last);
      }
      WriteVotes(out, message.votes);
      break;
    case Kind::kAccept:
    case Kind::kDecision:
      out.Long(message.slot);
      WriteEntry(out, message.entry);
      break;
    case Kind::kAccepted:
    case Kind::kReceived:
    case Kind::kFetchVotes:
      out.Long(message.slot);
      break;
    case Kind::kMissing:
      out.Long(message.slot);
      out.Long(message.last);
      break;
    case Kind::kOffer:
      WriteCopy(out, message.copy);
      break;
    case Kind::kPrepare:
    case Kind::kPreempted:
      break;
  }
  return std::move(out.data);
}

std::optional<Message> DecodeMessage(const Group& options, Peer from, std::string_view packet,
                                     std::string_view format) {
  const size_t limit = format.empty() ? kMaxPacketBytes : kMaxCheckpointPacketBytes;
  if (from >= options.size || from == options.peer || packet.size() > limit + options.overhead) {
    return std::nullopt;
  }

  try {
    Reader in{packet};
    if (format.empty()) {
      CheckHeader(in, options, from, "Paxos1");
    } else {
      CheckHeader(in, options, from, "Paxos2");
      if (in.Bytes(kMaxFormatBytes) != format) {
        return std::nullopt;
      }
    }

    Message message{static_cast<Kind>(in.Byte()), in.Number()};

    // A restarted learner can ask for a gap before it knows who leads.
    // Its request never claims a ballot or a vote.
    const Slot last = format.empty() ? kMaxSlots : kLastSlot;
    if (message.kind == Kind::kMissing) {
      message.slot = ReadSlot(in, last);
      message.last = ReadSlot(in, last);
      in.End();
      if (message.ballot != 0 || message.last < message.slot || message.last - message.slot >= kSendWindow) {
        return std::nullopt;
      }
      return message;
    }

    if (message.ballot == 0) {
      return std::nullopt;
    }

    // Peer i owns ballots i + 1, i + 1 + size, ... . An acceptor sends
    // its replies back to that owner. A preemption carries the higher floor.
    const Peer owner = (message.ballot - 1) % options.size;
    switch (message.kind) {
      case Kind::kOffer:
        if (format.empty() || from != owner) {
          return std::nullopt;
        }
        message.copy = ReadCopy(in, from, message.ballot);
        if (!message.copy) {
          return std::nullopt;
        }
        break;
      case Kind::kPrepare:
      case Kind::kAccept:
      case Kind::kDecision:
        if (owner != from) {
          return std::nullopt;
        }
        if (message.kind != Kind::kPrepare) {
          message.slot = ReadSlot(in, last);
          message.entry = ReadEntry(in, message.ballot);
        }
        break;
      case Kind::kFetchVotes:
        if (format.empty() || owner != from) {
          return std::nullopt;
        }
        message.slot = ReadSlot(in, last);
        break;
      case Kind::kAccepted:
      case Kind::kReceived:
        if (owner != options.peer) {
          return std::nullopt;
        }
        message.slot = ReadSlot(in, last);
        break;
      case Kind::kPromise:
      case Kind::kVotePage:
        if (owner != options.peer) {
          return std::nullopt;
        }
        ReadPromise(in, message, from, !format.empty());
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
