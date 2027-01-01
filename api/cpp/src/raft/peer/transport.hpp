#pragma once

#include "endpoint.hpp"

namespace quorumkit::raft::peer {

size_t InstallBytes(const ReplicaConfig& sender, std::string_view to, size_t image);
std::string Encode(const OutboundRequest& request, Store& store);
Reply DecodeReply(RequestKind kind, Reader input);
std::string Receive(Driver& driver, TimeMs now, const protocol::Route& route, Reader input, const Store& store,
                    const std::optional<OfferLane>& receiver, std::optional<Candidate>& candidate,
                    Installations& installs);
std::string Install(Driver& driver, TimeMs now, Store& store, const Candidate& candidate, std::vector<Update>& updates,
                    Installations& installs);

}  // namespace quorumkit::raft::peer
