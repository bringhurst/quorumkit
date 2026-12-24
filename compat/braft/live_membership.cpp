#include <algorithm>
#include <utility>

#include "cli.pb.h"
#include "live_internal.hpp"
#include "peer_endpoint.hpp"

namespace quorumkit::braft {

namespace {

void EditVoter(std::vector<std::string>& voters, const std::string& peer, bool add) {
  if (!add) {
    std::erase(voters, peer);
  } else if (std::ranges::find(voters, peer) == voters.end()) {
    voters.push_back(peer);
  }
}

}  // namespace

std::error_code LiveReplica::Impl::TransferLeadership(const RpcPacket& packet) {
  compat::wire::TransferLeaderRequest request;
  if (!request.ParseFromString(packet.body)) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  std::optional<std::string> peer;
  if (request.has_peer_id()) {
    if (detail::PeerEndpoint(request.peer_id()).empty()) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    peer = request.peer_id();
  }

  raft::Status status;
  if (auto ec = driver->GetStatus(status)) {
    return ec;
  }

  return driver->TransferLeadership(detail::LiveNow(), status.hard_state.term, std::move(peer));
}

void LiveReplica::Impl::ChangePeers(RpcMethod method, const RpcPacket& packet, RpcReply reply) {
  ReplicaView view;
  if (auto ec = driver->GetView(view)) {
    reply(ec, {});
    return;
  }

  const auto& current = view.voters.peers;
  std::vector<std::string> target;
  if (method == RpcMethod::kChangePeers) {
    compat::wire::ChangePeersRequest request;
    if (!request.ParseFromString(packet.body)) {
      reply(std::make_error_code(std::errc::invalid_argument), {});
      return;
    }

    target.assign(request.new_peers().begin(), request.new_peers().end());
  } else {
    compat::wire::PeerChangeRequest request;
    if (!request.ParseFromString(packet.body) || detail::PeerEndpoint(request.peer_id()).empty()) {
      reply(std::make_error_code(std::errc::invalid_argument), {});
      return;
    }

    target = current;
    EditVoter(target, request.peer_id(), method == RpcMethod::kAddPeer);
  }

  if (std::ranges::any_of(target, [](const auto& peer) { return detail::PeerEndpoint(peer).empty(); })) {
    reply(std::make_error_code(std::errc::invalid_argument), {});
    return;
  }

  compat::wire::ChangePeersResponse response;
  for (const auto& peer : current) {
    response.add_old_peers(peer);
  }

  for (const auto& peer : target) {
    response.add_new_peers(peer);
  }

  RpcPacket result;
  if (!response.SerializeToString(&result.body)) {
    reply(std::make_error_code(std::errc::io_error), {});
    return;
  }

  ChangeVoters(
      view.status.hard_state.term, std::move(target),
      [reply = std::move(reply), result = std::move(result)](auto ec) mutable { reply(ec, std::move(result)); });
}

bool LiveReplica::Impl::QueueVoterEdit(uint64_t term, std::string peer, bool add, Completion done) {
  return Enqueue([term, peer = std::move(peer), add, done = std::move(done)](Impl& state) mutable {
    ReplicaView view;
    auto ec = state.driver->GetView(view);
    if (!ec && detail::PeerEndpoint(peer).empty()) {
      ec = std::make_error_code(std::errc::invalid_argument);
    }

    if (ec) {
      if (done) {
        done(ec);
      }
      return;
    }

    auto voters = std::move(view.voters.peers);
    EditVoter(voters, peer, add);
    state.ChangeVoters(term, std::move(voters), std::move(done));
  });
}

void LiveReplica::Impl::ChangeVoters(uint64_t term, std::vector<std::string> peers, Completion done) {
  const auto ec = voter_change ? std::make_error_code(std::errc::operation_in_progress)
                               : driver->ChangeVoters(detail::LiveNow(), term, peers);
  if (ec) {
    if (done) {
      done(ec);
    }
    return;
  }

  voter_change = VoterChange{term, std::move(peers), std::move(done)};
}

void LiveReplica::Impl::ObserveVoterChange(const ReplicaView& view) {
  if (!voter_change) {
    return;
  }

  const auto& target = voter_change->target;
  const auto& voters = view.voters.peers;
  if (!view.changing_voters && view.applied >= view.configuration_index &&
      std::is_permutation(voters.begin(), voters.end(), target.begin(), target.end())) {
    FinishVoterChange({});
  } else if (view.status.role != QUORUMKIT_RAFT_LEADER || view.status.hard_state.term != voter_change->term) {
    FinishVoterChange(std::make_error_code(std::errc::operation_not_permitted));
  } else if (!view.changing_voters) {
    FinishVoterChange(std::make_error_code(std::errc::timed_out));
  }
}

void LiveReplica::Impl::FinishVoterChange(std::error_code ec) {
  auto change = std::exchange(voter_change, std::nullopt);
  if (change && change->done) {
    change->done(ec);
  }
}

}  // namespace quorumkit::braft
