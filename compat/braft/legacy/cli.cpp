#include "cli.hpp"

#include <brpc/channel.h>
#include <butil/errno.h>

#include <cerrno>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "peer_id.hpp"
#include "quorumkit/braft/cli_client.hpp"

namespace quorumkit::braft::legacy {

using ::braft::Configuration;
using ::braft::GroupId;
using ::braft::PeerId;
using ::braft::cli::CliOptions;

namespace {

butil::Status WithReplica(const GroupId& group, const PeerId& peer, std::string_view id, const CliOptions& options,
                          const auto& call) {
  if (peer.is_empty() || options.timeout_ms < -1 || options.max_retry < -1) {
    return {EINVAL, "Invalid CLI destination or options"};
  }

  brpc::ChannelOptions settings;
  settings.protocol = "baidu_std";
  settings.timeout_ms = options.timeout_ms;
  settings.max_retry = options.max_retry;
  brpc::Channel channel;
  if (channel.Init(peer.addr, &settings) != 0) {
    return {EHOSTUNREACH, "Cannot open CLI channel to %s", peer.to_string().c_str()};
  }

  if (auto error = call(CliClient(channel, group, id))) {
    return {error.value(), "CLI call to %s: %s", peer.to_string().c_str(), berror(error.value())};
  }

  return {};
}

}  // namespace

butil::Status FindLeader(const GroupId& group, const Configuration& voters, const CliOptions& options, Leader& leader) {
  if (group.empty() || voters.empty()) {
    return {EINVAL, "Empty group or voter list"};
  }

  butil::Status status;
  for (const auto& peer : voters) {
    status = WithReplica(group, peer, peer.to_string(), options,
                         [&](const auto& client) { return client.GetLeader(leader.id); });
    if (!status.ok()) {
      continue;
    }

    const auto reported = DecodePeerId(leader.id);
    if (!reported || reported->is_empty()) {
      status.set_error(EPROTO, "Invalid CLI leader reply from %s", peer.to_string().c_str());
      continue;
    }

    leader.peer = *reported;
    return {};
  }

  return status;
}

}  // namespace quorumkit::braft::legacy

namespace braft::cli {
namespace {

namespace compat = quorumkit::braft;
using compat::legacy::FindLeader;
using compat::legacy::Leader;
using compat::legacy::WithReplica;

using VoterEdit = std::error_code (compat::CliClient::*)(std::string_view) const;

std::vector<std::string> PeerNames(const Configuration& configuration) {
  std::vector<std::string> names;
  names.reserve(configuration.size());
  for (const auto& peer : configuration) {
    names.push_back(peer.to_string());
  }

  return names;
}

butil::Status EditPeer(const GroupId& group, const Configuration& voters, const PeerId& peer, const CliOptions& options,
                       VoterEdit edit) {
  if (peer.is_empty()) {
    return {EINVAL, "Empty peer for voter edit"};
  }

  Leader leader;
  if (auto status = FindLeader(group, voters, options, leader); !status.ok()) {
    return status;
  }

  return WithReplica(group, leader.peer, leader.id, options,
                     [&](const auto& client) { return (client.*edit)(peer.to_string()); });
}

}  // namespace

butil::Status add_peer(const GroupId& group, const Configuration& voters, const PeerId& peer,
                       const CliOptions& options) {
  return EditPeer(group, voters, peer, options, &compat::CliClient::AddVoter);
}

butil::Status remove_peer(const GroupId& group, const Configuration& voters, const PeerId& peer,
                          const CliOptions& options) {
  return EditPeer(group, voters, peer, options, &compat::CliClient::RemoveVoter);
}

butil::Status change_peers(const GroupId& group, const Configuration& voters, const Configuration& replacement,
                           const CliOptions& options) {
  if (replacement.empty()) {
    return {EINVAL, "Empty replacement voter list"};
  }

  Leader leader;
  if (auto status = FindLeader(group, voters, options, leader); !status.ok()) {
    return status;
  }

  const auto names = PeerNames(replacement);
  return WithReplica(group, leader.peer, leader.id, options,
                     [&](const auto& client) { return client.ChangeVoters(names); });
}

butil::Status transfer_leader(const GroupId& group, const Configuration& voters, const PeerId& target,
                              const CliOptions& options) {
  Leader leader;
  if (auto status = FindLeader(group, voters, options, leader); !status.ok()) {
    return status;
  }

  if (leader.peer == target) {
    return {};
  }

  return WithReplica(group, leader.peer, leader.id, options, [&](const auto& client) {
    if (target.is_empty()) {
      return client.TransferLeadership();
    }

    return client.TransferLeadership(target.to_string());
  });
}

butil::Status reset_peer(const GroupId& group, const PeerId& peer, const Configuration& replacement,
                         const CliOptions& options) {
  if (group.empty() || replacement.empty()) {
    return {EINVAL, "Empty group or replacement voter list"};
  }

  const auto names = PeerNames(replacement);
  return WithReplica(group, peer, peer.to_string(), options,
                     [&](const auto& client) { return client.ResetVoters(names); });
}

butil::Status snapshot(const GroupId& group, const PeerId& peer, const CliOptions& options) {
  if (group.empty()) {
    return {EINVAL, "Empty group"};
  }

  return WithReplica(group, peer, peer.to_string(), options,
                     [](const auto& client) { return client.CaptureSnapshot(); });
}

}  // namespace braft::cli
