#include "quorumkit/braft/vote_receiver.hpp"

#include <algorithm>
#include <limits>
#include <utility>

#include "request_vote.pb.h"

namespace quorumkit::braft {
namespace {

constexpr auto kMaxLogIndex = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
constexpr std::size_t kMaxVoteRequestSize = 4096;

std::optional<uint64_t> FindVoter(const std::vector<std::string>& voters, std::string_view peer) {
  const auto it = std::lower_bound(voters.begin(), voters.end(), peer);
  if (it == voters.end() || *it != peer) {
    return std::nullopt;
  }

  return static_cast<uint64_t>(it - voters.begin());
}

}  // namespace

VoteReceiver::VoteReceiver(VoterOptions options, HardState durable, Replica replica)
    : options_(std::move(options)), durable_(std::move(durable)), replica_(std::move(replica)) {}

std::optional<VoteReceiver> VoteReceiver::Open(VoterOptions options, std::error_code& ec) {
  std::sort(options.voters.begin(), options.voters.end());
  if (options.group_id.empty() || options.voters.empty() || options.voters.front().empty() ||
      std::adjacent_find(options.voters.begin(), options.voters.end()) != options.voters.end() ||
      !FindVoter(options.voters, options.local_peer) || options.last_log.index > kMaxLogIndex) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return std::nullopt;
  }

  HardState durable;
  ec = LoadHardState(options.metadata_directory, durable);
  if (ec) {
    return std::nullopt;
  }

  std::optional<uint64_t> voted_for;
  if (durable.voted_for) {
    voted_for = FindVoter(options.voters, *durable.voted_for);
  }

  if ((durable.voted_for && !voted_for) || options.last_log.term > static_cast<uint64_t>(durable.term) ||
      (options.last_log.index == 0) != (options.last_log.term == 0)) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return std::nullopt;
  }

  auto replica = Replica::Create({.term = static_cast<uint64_t>(durable.term),
                                  .voted_for = voted_for.value_or(0),
                                  .has_vote = voted_for.has_value()},
                                 options.last_log);
  if (!replica) {
    ec = std::make_error_code(std::errc::io_error);
    return std::nullopt;
  }

  return VoteReceiver{std::move(options), std::move(durable), std::move(*replica)};
}

std::error_code VoteReceiver::RequestVote(std::string_view request, std::string& response) {
  if (failed_) {
    return std::make_error_code(std::errc::state_not_recoverable);
  }

  compat::wire::RequestVoteRequest message;
  if (request.size() > kMaxVoteRequestSize ||
      !message.ParseFromArray(request.data(), static_cast<int>(request.size())) ||
      message.group_id() != options_.group_id || message.peer_id() != options_.local_peer || message.term() <= 0 ||
      message.last_log_term() < 0 || message.last_log_term() > message.term() || message.last_log_index() < 0 ||
      (message.last_log_index() == 0) != (message.last_log_term() == 0)) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  auto candidate = FindVoter(options_.voters, message.server_id());
  if (!candidate) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  auto result = replica_.RequestVote({.term = static_cast<uint64_t>(message.term()),
                                      .candidate = *candidate,
                                      .last_log = {.term = static_cast<uint64_t>(message.last_log_term()),
                                                   .index = static_cast<uint64_t>(message.last_log_index())}});

  HardState next{.term = static_cast<int64_t>(result.hard_state.term), .voted_for = std::nullopt};
  if (result.hard_state.has_vote) {
    next.voted_for = options_.voters.at(result.hard_state.voted_for);
  }

  if (next.term != durable_.term || next.voted_for != durable_.voted_for) {
    if (auto ec = SaveHardState(options_.metadata_directory, next)) {
      failed_ = true;
      return ec;
    }

    durable_ = std::move(next);
  }

  compat::wire::RequestVoteResponse reply;
  reply.set_term(durable_.term);
  reply.set_granted(result.granted);
  if (!reply.SerializeToString(&response)) {
    return std::make_error_code(std::errc::io_error);
  }

  return {};
}

}  // namespace quorumkit::braft
