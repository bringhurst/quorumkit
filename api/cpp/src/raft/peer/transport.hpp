#pragma once

#include "endpoint.hpp"

namespace quorumkit::raft::peer {

std::string Encode(const OutboundRequest& request, const Store& store);
Reply DecodeReply(RequestKind kind, Reader input);
std::string Receive(Driver& driver, TimeMs now, const protocol::Route& route, Reader input, const Store& store,
                    std::optional<Candidate>& candidate, Installations& installs);
std::string Install(Driver& driver, TimeMs now, Store& store, const Candidate& candidate, std::vector<Update>& updates,
                    Installations& installs);

}  // namespace quorumkit::raft::peer
