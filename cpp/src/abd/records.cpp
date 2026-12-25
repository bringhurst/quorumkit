#include "records.hpp"

#include <stdexcept>
#include <utility>

#include "record_io.hpp"

namespace quorumkit::abd {
namespace {

// A sends Steve to B. B later copies it to C. Which peer sent the copy?
// B owns the request. A owns the tag. Check the packet's immediate sender
// against the transport, then check the tag against the writer policy.
using bytes::InvalidPacket;
using bytes::Reader;
using bytes::Writer;

void Header(Writer& out, const Options& options, std::string_view format) {
  out.Bytes(format);
  out.Bytes(options.group);
  out.Long(options.size);
  // Every peer number still denotes its original single-writer group.
  out.Long(options.writer.value_or(UINT64_MAX));
  out.Bytes(options.encoding);
  out.Bytes(options.initial);
  out.Long(options.peer);
}

void CheckHeader(Reader& in, const Options& options, Peer sender, std::string_view format) {
  if (in.Bytes() != format || in.Bytes() != options.group || in.Number() != options.size ||
      in.Number() != options.writer.value_or(UINT64_MAX) || in.Bytes() != options.encoding ||
      in.Bytes() != options.initial || in.Number() != sender) {
    throw InvalidPacket();
  }
}

void WriteTag(Writer& out, Tag tag) {
  out.Long(tag.counter);
  out.Long(tag.writer);
}

Tag ReadTag(Reader& in, const Options& options) {
  const Tag tag{in.Number(), in.Number()};
  const bool allowed = tag.counter == 0 ? tag.writer == 0 : !options.writer || tag.writer == *options.writer;
  if (tag.counter > INT64_MAX || tag.writer >= options.size || !allowed) {
    throw InvalidPacket();
  }
  return tag;
}

Cell ReadCell(Reader& in, const Options& options) {
  Cell cell{ReadTag(in, options), in.Bytes()};
  if (cell.value.size() > kMaxValue || (cell.tag.counter == 0 && cell.value != options.initial)) {
    throw InvalidPacket();
  }
  return cell;
}

// Catch accidental damage during storage. The host still has to prevent
// replacement by an older, intact generation. See RFC 1950, section 2.2.
uint32_t Adler32(std::string_view data) {
  uint32_t a = 1;
  uint32_t b = 0;
  for (unsigned char byte : data) {
    a = (a + byte) % 65521;
    b = (b + a) % 65521;
  }
  return (b << 16) | a;
}

// Each format carries at most two values, two names and fixed fields.
constexpr size_t kMaxRecord = 2 * kMaxValue + 2 * 255 + 256;

}  // namespace

Image Encode(const Options& options, const Disk& disk) {
  Writer out;
  Header(out, options, "AbdDisk1");
  out.Long(disk.generation);
  out.Long(disk.sequence);
  out.Long(disk.reserved);
  WriteTag(out, disk.cell.tag);
  out.Bytes(disk.cell.value);
  out.Long(Adler32(out.data));
  return {disk.generation, std::move(out.data)};
}

Disk Recover(const Options& options, const Image& image) {
  if (image.bytes.size() > kMaxRecord) {
    throw InvalidPacket();
  }
  Reader in{image.bytes};
  CheckHeader(in, options, options.peer, "AbdDisk1");
  Disk disk{in.Number(), in.Number(), in.Number(), ReadCell(in, options)};
  const auto checksum = in.Number();
  in.End();

  const auto body = std::string_view(image.bytes).substr(0, image.bytes.size() - 8);
  if (checksum != Adler32(body) || disk.generation != image.generation || disk.generation > INT64_MAX ||
      disk.sequence >= disk.generation) {
    throw InvalidPacket();
  }

  // A writer may jump from zero to eight on its first query. The local
  // cell covers every reservation, including one overtaken by a copy.
  const auto tag = disk.cell.tag;
  if (options.writer) {
    if (disk.reserved > disk.sequence || disk.reserved != (options.peer == *options.writer ? tag.counter : 0)) {
      throw InvalidPacket();
    }
  } else if (disk.reserved > tag.counter || (disk.sequence == 0 && disk.reserved != 0) ||
             (tag.writer == options.peer && disk.reserved != tag.counter)) {
    throw InvalidPacket();
  }
  return disk;
}

std::string Encode(const Options& options, const Message& message) {
  Writer out;
  Header(out, options, "Abd1");
  out.Byte(static_cast<uint8_t>(message.kind));
  out.Long(message.request.owner);
  out.Long(message.request.sequence);
  switch (message.kind) {
    case Kind::kQuery:
      break;
    case Kind::kReport:
    case Kind::kCopy:
      WriteTag(out, message.cell.tag);
      out.Bytes(message.cell.value);
      break;
    case Kind::kAck:
      WriteTag(out, message.cell.tag);
      WriteTag(out, message.saved);
      break;
  }
  return std::move(out.data);
}

std::optional<Message> Decode(const Options& options, Peer from, std::string_view packet) {
  if (from >= options.size || from == options.peer || packet.size() > kMaxRecord) {
    return std::nullopt;
  }

  try {
    Reader in{packet};
    CheckHeader(in, options, from, "Abd1");
    Message message{static_cast<Kind>(in.Byte()), {in.Number(), in.Number()}};
    const bool request = message.kind == Kind::kQuery || message.kind == Kind::kCopy;
    if (message.request.owner != (request ? from : options.peer) || message.request.sequence == 0 ||
        message.request.sequence > INT64_MAX) {
      return std::nullopt;
    }

    switch (message.kind) {
      case Kind::kQuery:
        break;
      case Kind::kReport:
      case Kind::kCopy:
        message.cell = ReadCell(in, options);
        break;
      case Kind::kAck:
        message.cell.tag = ReadTag(in, options);
        message.saved = ReadTag(in, options);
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

}  // namespace quorumkit::abd
