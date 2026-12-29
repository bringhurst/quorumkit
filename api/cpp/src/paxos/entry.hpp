#pragma once

#include "record_io.hpp"
#include "records.hpp"

namespace quorumkit::paxos {

// What did B save in the hole before Alice's correction? Keep the same tag
// in packets and on disk. A zero-byte command must reach the application.
inline void WriteEntry(bytes::Writer& out, const Entry& entry) {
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

inline Entry ReadEntry(bytes::Reader& in, Ballot ballot) {
  switch (in.Byte()) {
    case 0:
      return std::monostate{};
    case 1:
      return in.Bytes(kMaxCommandBytes);
    case 2: {
      const auto origin = in.Number();
      if (origin == 0 || origin > ballot) {
        throw bytes::InvalidPacket();
      }
      return Marker{origin};
    }
    default:
      throw bytes::InvalidPacket();
  }
}

}  // namespace quorumkit::paxos
