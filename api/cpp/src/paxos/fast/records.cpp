#include "records.hpp"

#include <utility>

#include "adler32.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos::fast {
namespace {

// Can a promise from last week's drawing help us sell this one?
// Check the drawing, all three quorum sizes and the sender before
// counting a reply. Keep the round number so a vote keeps its kind.
using bytes::InvalidPacket;
using bytes::Reader;
using bytes::Writer;

constexpr std::string_view kDisk = "FastDisk1";
constexpr std::string_view kWire = "Fast1";

void Header(Writer& out, std::string_view format, const Group& group) {
  const auto& q = group.quorum;
  out.Bytes(format);
  out.Bytes(group.name);
  out.Byte(q.size);
  out.Byte(q.prepare_count);
  out.Byte(q.classic_count);
  out.Byte(q.fast_count);
  out.Byte(group.peer);
}

std::string Finish(Writer out) {
  out.Long(bytes::Adler32(out.data));
  return std::move(out.data);
}

Reader Open(std::string_view record, std::string_view format, const Group& group, Peer peer) {
  if (record.size() < 8 || record.size() > kMaxRecordBytes) {
    throw InvalidPacket();
  }

  const auto body = record.substr(0, record.size() - 8);
  Reader trailer{record.substr(body.size())};
  Reader in{body};
  const auto& q = group.quorum;
  if (trailer.Number() != bytes::Adler32(body) || in.Bytes(format.size()) != format ||
      in.Bytes(kMaxGroupBytes) != group.name || in.Byte() != q.size || in.Byte() != q.prepare_count ||
      in.Byte() != q.classic_count || in.Byte() != q.fast_count || in.Byte() != peer) {
    throw InvalidPacket();
  }
  return in;
}

void WriteVote(Writer& out, const Vote& vote) {
  out.Long(vote.round);
  if (vote.round != 0) {
    out.Bytes(vote.command);
  }
}

Vote ReadVote(Reader& in) {
  const auto round = in.Number();
  return {round, round == 0 ? std::string{} : in.Bytes(kMaxCommandBytes)};
}

}  // namespace

std::string EncodeImage(const Group& group, const Disk& disk) {
  Writer out;
  Header(out, kDisk, group);
  out.Long(disk.promised);
  WriteVote(out, disk.vote);
  return Finish(std::move(out));
}

Disk DecodeImage(const Group& group, std::string_view image) {
  auto in = Open(image, kDisk, group, group.peer);
  Disk disk{in.Number(), ReadVote(in)};
  in.End();

  if (disk.vote.round > disk.promised) {
    throw InvalidPacket();
  }
  return disk;
}

std::string EncodeMessage(const Group& group, const Message& message) {
  Writer out;
  Header(out, kWire, group);
  out.Byte(static_cast<uint8_t>(message.kind));
  out.Long(message.round);
  switch (message.kind) {
    case Kind::kPrepare:
    case Kind::kOpen:
      break;
    case Kind::kPromise:
      WriteVote(out, message.vote);
      break;
    case Kind::kPreempted:
      out.Long(message.floor);
      break;
    case Kind::kAccept:
    case Kind::kVoted:
      out.Bytes(message.vote.command);
      break;
  }
  return Finish(std::move(out));
}

std::optional<Message> DecodeMessage(const Group& group, Peer sender, std::string_view packet) {
  if (sender >= group.quorum.size || sender == group.peer) {
    return std::nullopt;
  }

  try {
    auto in = Open(packet, kWire, group, sender);
    Message message{static_cast<Kind>(in.Byte()), in.Number()};
    const auto round = message.round;
    if (round == 0) {
      return std::nullopt;
    }

    // Only the coordinator can issue an invitation. Only that same
    // coordinator can use a promise or a refusal for this round.
    switch (message.kind) {
      case Kind::kPrepare:
      case Kind::kOpen:
      case Kind::kAccept:
        if (!quorumkit_paxos_fast_prepare(group.quorum, group.peer, sender, 0, round)) {
          return std::nullopt;
        }
        if (message.kind == Kind::kOpen && quorumkit_paxos_fast_kind(round) != QUORUMKIT_PAXOS_FAST_ROUND) {
          return std::nullopt;
        }
        if (message.kind == Kind::kAccept) {
          message.vote = {round, in.Bytes(kMaxCommandBytes)};
        }
        break;
      case Kind::kPromise:
      case Kind::kPreempted:
        if (!quorumkit_paxos_fast_prepare(group.quorum, sender, group.peer, 0, round)) {
          return std::nullopt;
        }
        if (message.kind == Kind::kPromise) {
          message.vote = ReadVote(in);
          if (message.vote.round >= round) {
            return std::nullopt;
          }
        } else {
          message.floor = in.Number();
          if (message.floor <= round) {
            return std::nullopt;
          }
        }
        break;
      case Kind::kVoted:
        message.vote = {round, in.Bytes(kMaxCommandBytes)};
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

}  // namespace quorumkit::paxos::fast
