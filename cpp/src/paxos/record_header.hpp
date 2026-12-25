#pragma once

#include <string_view>

#include "quorumkit/paxos/driver.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos {

// Could a delayed promise from yesterday's drawing count in today's vote?
// Check the group, quorum sizes and authenticated peer before reading votes.
// The same header ties a disk image to its one owner.
inline void Header(bytes::Writer& out, const Options& options, std::string_view format) {
  out.Bytes(format);
  out.Bytes(options.group);
  out.Long(options.quorum.size);
  out.Long(options.quorum.prepare_count);
  out.Long(options.quorum.accept_count);
  out.Long(options.peer);
}

inline void CheckHeader(bytes::Reader& in, const Options& options, Peer peer, std::string_view format) {
  if (in.Bytes(format.size()) != format || in.Bytes(kMaxGroupBytes) != options.group ||
      in.Number() != options.quorum.size || in.Number() != options.quorum.prepare_count ||
      in.Number() != options.quorum.accept_count || in.Number() != peer) {
    throw bytes::InvalidPacket();
  }
}

}  // namespace quorumkit::paxos
