#pragma once

#include <string_view>

#include "group.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos {

// Could yesterday's promise count in today's drawing? Match the whole
// voting policy before reading any votes. A named policy adds "Set" to
// the format so a count reader can reject it before looking at the masks.
inline void Header(bytes::Writer& out, const Group& options, std::string_view format) {
  out.Bytes(options.Version(format));
  out.data.append(options.identity);
  out.Long(options.peer);
}

inline void CheckHeader(bytes::Reader& in, const Group& options, Peer peer, std::string_view format) {
  const auto version = options.Version(format);
  if (in.Bytes(version.size()) != version || !in.data.starts_with(options.identity)) {
    throw bytes::InvalidPacket();
  }

  in.data.remove_prefix(options.identity.size());
  if (in.Number() != peer) {
    throw bytes::InvalidPacket();
  }
}

}  // namespace quorumkit::paxos
