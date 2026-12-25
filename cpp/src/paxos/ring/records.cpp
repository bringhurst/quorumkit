#include "records.hpp"

#include <utility>

#include "adler32.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos::ring {
namespace {

// Can a direct Paxos accept look like B's vote on the ring? Give the
// drawing its own packet and disk formats. Check the group and immediate
// sender before reading the path. The checksum catches accidental damage.
using bytes::InvalidPacket;
using bytes::Reader;
using bytes::Writer;

constexpr std::string_view kDisk = "RingDisk1";
constexpr std::string_view kWire = "Ring1";
constexpr size_t kRecordBytes = 2048;  // One name, one command and two paths of up to 64 peers.

void Header(Writer& out, std::string_view format, const Group& group) {
  out.Bytes(format);
  out.Bytes(group.name);
  out.Byte(group.size);
  out.Byte(group.peer);
}

std::string Finish(Writer out) {
  out.Long(bytes::Adler32(out.data));
  return std::move(out.data);
}

Reader Open(std::string_view record, std::string_view format, const Group& group, Peer peer) {
  if (record.size() < 8 || record.size() > kRecordBytes) {
    throw InvalidPacket();
  }

  const auto body = record.substr(0, record.size() - 8);
  Reader trailer{record.substr(body.size())};
  Reader in{body};
  if (trailer.Number() != bytes::Adler32(body) || in.Bytes(format.size()) != format ||
      in.Bytes(kMaxGroupBytes) != group.name || in.Byte() != group.size || in.Byte() != peer) {
    throw InvalidPacket();
  }
  return in;
}

void WritePath(Writer& out, const Path& path) {
  out.Byte(path.size());
  for (auto peer : path) {
    out.Byte(peer);
  }
}

Path ReadPath(Reader& in, const Group& group) {
  const auto count = in.Byte();
  if (count > group.size) {
    throw InvalidPacket();
  }

  Path path(count);
  for (auto& peer : path) {
    peer = in.Byte();
  }
  return path;
}

void WriteRoute(Writer& out, const Route& route) {
  out.Long(route.ballot);
  WritePath(out, route.path);
}

Route ReadRoute(Reader& in, const Group& group) { return {in.Number(), ReadPath(in, group)}; }

void WriteVote(Writer& out, const Vote& vote) {
  out.Long(vote.ballot);
  if (vote.ballot != 0) {
    out.Bytes(vote.command);
  }
}

Vote ReadVote(Reader& in) {
  const auto ballot = in.Number();
  return {ballot, ballot == 0 ? std::string{} : in.Bytes(kMaxCommandBytes)};
}

// A promise or a refusal must come from a voter and reach the owner.
// The vote and decision hops have different rules in Ring.lean.
bool Reply(const Group& group, const Route& route, Peer sender) {
  return quorumkit_paxos_ring_prepare(View(group, route), sender, group.peer, 0);
}

}  // namespace

std::string EncodeImage(const Group& group, const Disk& disk) {
  Writer out;
  Header(out, kDisk, group);
  WriteRoute(out, disk.pinned);
  WriteVote(out, disk.vote);
  return Finish(std::move(out));
}

Disk Recover(const Group& group, std::string_view image) {
  auto in = Open(image, kDisk, group, group.peer);
  Disk disk{ReadRoute(in, group), ReadVote(in)};
  in.End();

  const auto& route = disk.pinned;
  if (disk.vote.ballot > route.ballot) {
    throw InvalidPacket();
  }
  if (route.ballot == 0 && route.path.empty()) {
    return disk;
  }
  if (route.path.empty() || !quorumkit_paxos_ring_prepare(View(group, route), group.peer, route.path.front(), 0)) {
    throw InvalidPacket();
  }
  return disk;
}

std::string EncodeMessage(const Group& group, const Message& message) {
  Writer out;
  Header(out, kWire, group);
  out.Byte(static_cast<uint8_t>(message.kind));
  WriteRoute(out, message.route);
  switch (message.kind) {
    case Kind::kPrepare:
      break;
    case Kind::kPromise:
      WriteVote(out, message.vote);
      break;
    case Kind::kVote:
    case Kind::kDecision:
      WriteVote(out, message.vote);
      WritePath(out, message.passed);
      break;
    case Kind::kPreempted:
      out.Long(message.floor);
      break;
  }
  return Finish(std::move(out));
}

std::optional<Message> DecodeMessage(const Group& group, Peer sender, std::string_view packet) {
  if (sender >= group.size || sender == group.peer) {
    return std::nullopt;
  }

  try {
    auto in = Open(packet, kWire, group, sender);
    Message message{static_cast<Kind>(in.Byte()), ReadRoute(in, group)};
    const auto& route = message.route;
    if (!quorumkit_paxos_ring_valid(View(group, route))) {
      return std::nullopt;
    }

    switch (message.kind) {
      case Kind::kPrepare:
        if (!quorumkit_paxos_ring_prepare(View(group, route), group.peer, sender, 0)) {
          return std::nullopt;
        }
        break;
      case Kind::kPromise:
        message.vote = ReadVote(in);
        if (!Reply(group, route, sender) || message.vote.ballot >= route.ballot) {
          return std::nullopt;
        }
        break;
      case Kind::kVote:
      case Kind::kDecision:
        message.vote = ReadVote(in);
        message.passed = ReadPath(in, group);
        if (message.vote.ballot != route.ballot) {
          return std::nullopt;
        }
        break;
      case Kind::kPreempted:
        message.floor = in.Number();
        if (!Reply(group, route, sender) || message.floor <= route.ballot) {
          return std::nullopt;
        }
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

}  // namespace quorumkit::paxos::ring
