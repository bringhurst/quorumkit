#pragma once

#include "store.hpp"

namespace quorumkit::raft::peer {

std::string Encode(const OutboundRequest& request, const Store& store);
Reply DecodeReply(RequestKind kind, Reader input);
std::string Receive(Driver& driver, TimeMs now, const protocol::Route& route, Reader input, Store& store,
                    Writer& applied, bool snapshots);

}  // namespace quorumkit::raft::peer
