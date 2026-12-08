#ifndef QUORUMKIT_REPLICA_HPP
#define QUORUMKIT_REPLICA_HPP

#include <cstddef>
#include <memory>
#include <optional>
#include <span>

#include "quorumkit.h"
#include "quorumkit/types.hpp"

namespace quorumkit {

using HardState = quorumkit_hard_state;
using VoteResult = quorumkit_vote_result;
using VoteReply = quorumkit_vote_reply;
using Match = quorumkit_match;

struct VoteRequest {
  uint64_t term;
  uint64_t candidate;
  LogPosition last_log;
};

struct Status {
  HardState hard_state;
  LogPosition last_log;
  quorumkit_role role;
  uint64_t pre_vote_term;
  uint64_t pre_vote_round;
};

struct AppendResult {
  HardState hard_state;
  LogPosition last_log;
  bool accepted;
  std::size_t keep;
  std::size_t skip;
  uint64_t committed;
};

struct LogView {
  LogPosition base{};
  std::span<const uint64_t> terms;
  uint64_t committed = 0;
};

struct AppendRequest {
  uint64_t term;
  LogPosition previous;
  std::span<const uint64_t> terms;
  uint64_t leader_commit;
};

struct ConfigurationView {
  std::span<const uint64_t> voters;
  std::span<const uint64_t> old_voters{};
};

class Replica final {
 public:
  [[nodiscard]] static std::optional<Replica> Create(HardState hard_state, LogPosition last_log) {
    auto* replica = quorumkit_replica_create(hard_state, ToC(last_log));
    if (replica == nullptr) {
      return std::nullopt;
    }

    return Replica{replica};
  }

  [[nodiscard]] Status GetStatus() const { return FromC(quorumkit_get_status(replica_.get())); }

  [[nodiscard]] std::optional<Status> BeginPreCampaign(ConfigurationView configuration, uint64_t self,
                                                       uint64_t max_term, uint64_t round) {
    if (!quorumkit_begin_pre_campaign(replica_.get(), ToC(configuration), self, max_term, round)) {
      return std::nullopt;
    }

    return GetStatus();
  }

  [[nodiscard]] Status ReceivePreVoteReply(uint64_t round, VoteReply reply) {
    return FromC(quorumkit_receive_pre_vote_reply(replica_.get(), round, reply));
  }

  // The host syncs the term and self vote before sending requests or serving
  // a proposal as the leader.
  [[nodiscard]] std::optional<Status> BeginCampaign(ConfigurationView configuration, uint64_t self, uint64_t max_term) {
    if (!quorumkit_begin_campaign(replica_.get(), ToC(configuration), self, max_term)) {
      return std::nullopt;
    }

    return GetStatus();
  }

  [[nodiscard]] Status ReceiveVoteReply(VoteReply reply) {
    return FromC(quorumkit_receive_vote_reply(replica_.get(), reply));
  }

  [[nodiscard]] Status ObserveTerm(uint64_t term) { return FromC(quorumkit_observe_term(replica_.get(), term)); }

  [[nodiscard]] Status HearLeader(uint64_t term) { return FromC(quorumkit_hear_leader(replica_.get(), term)); }

  [[nodiscard]] std::optional<bool> InstallSnapshot(uint64_t committed, LogPosition snapshot, uint64_t boundary_term) {
    bool keep;
    if (!quorumkit_install_snapshot(replica_.get(), committed, ToC(snapshot), boundary_term, &keep)) {
      return std::nullopt;
    }

    return keep;
  }

  [[nodiscard]] std::optional<LogPosition> AppendLocal(uint64_t max_index) {
    quorumkit_log_position next;
    if (!quorumkit_append_local(replica_.get(), max_index, &next)) {
      return std::nullopt;
    }

    return FromC(next);
  }

  [[nodiscard]] bool MembershipCaughtUp(std::span<const uint64_t> voters, std::span<const Match> matches) const {
    return quorumkit_membership_caught_up(replica_.get(), voters.data(), voters.size(), matches.data(), matches.size());
  }

  [[nodiscard]] bool MembershipCaughtUpThrough(uint64_t barrier, std::span<const uint64_t> voters,
                                               std::span<const Match> matches) const {
    return quorumkit_membership_caught_up_through(replica_.get(), barrier, voters.data(), voters.size(), matches.data(),
                                                  matches.size());
  }

  [[nodiscard]] std::optional<LogPosition> AppendMembership(uint64_t committed, uint64_t max_index,
                                                            std::span<const uint64_t> new_voters = {}) {
    quorumkit_log_position next;
    if (!quorumkit_append_membership(replica_.get(), committed, max_index, new_voters.data(), new_voters.size(),
                                     &next)) {
      return std::nullopt;
    }

    return FromC(next);
  }

  [[nodiscard]] Status MembershipCommitted(uint64_t committed) {
    return FromC(quorumkit_membership_committed(replica_.get(), committed));
  }

  [[nodiscard]] bool HasLeaderQuorum(std::span<const uint64_t> contacts) const {
    bool has_quorum = false;
    return quorumkit_has_leader_quorum(replica_.get(), contacts.data(), contacts.size(), &has_quorum) && has_quorum;
  }

  [[nodiscard]] std::optional<Status> CheckLeaderQuorum(std::span<const uint64_t> contacts) {
    quorumkit_status status;
    if (!quorumkit_check_leader_quorum(replica_.get(), contacts.data(), contacts.size(), &status)) {
      return std::nullopt;
    }

    return FromC(status);
  }

  [[nodiscard]] std::optional<uint64_t> LeaderCommit(LogPosition committed, std::span<const uint64_t> terms,
                                                     std::span<const Match> matches) const {
    uint64_t index;
    if (!quorumkit_leader_commit(replica_.get(), ToC(committed), {terms.data(), terms.size()}, matches.data(),
                                 matches.size(), &index)) {
      return std::nullopt;
    }

    return index;
  }

  [[nodiscard]] bool PreVote(uint64_t term, LogPosition last_log) const {
    return quorumkit_pre_vote(replica_.get(), term, ToC(last_log));
  }

  // The host writes the new term and vote to storage before replying.
  [[nodiscard]] VoteResult RequestVote(VoteRequest request) {
    return quorumkit_request_vote(replica_.get(), {request.term, request.candidate, ToC(request.last_log)});
  }

  // An empty result means the inputs are invalid. A rejected append can still
  // change the term and vote. Persist changes before replying.
  [[nodiscard]] std::optional<AppendResult> AppendEntries(LogView log, AppendRequest request) {
    quorumkit_append_result result;
    if (!quorumkit_append_entries(
            replica_.get(), {ToC(log.base), {log.terms.data(), log.terms.size()}, log.committed},
            {request.term, ToC(request.previous), {request.terms.data(), request.terms.size()}, request.leader_commit},
            &result)) {
      return std::nullopt;
    }

    return FromC(result);
  }

  // Keep the live replica unchanged until the planned writes have synced.
  [[nodiscard]] std::optional<Replica> PrepareAppend(LogView log, AppendRequest request, AppendResult& result) const {
    quorumkit_append_result plan;
    auto* next = quorumkit_prepare_append(
        replica_.get(), {ToC(log.base), {log.terms.data(), log.terms.size()}, log.committed},
        {request.term, ToC(request.previous), {request.terms.data(), request.terms.size()}, request.leader_commit},
        &plan);
    if (next == nullptr) {
      return std::nullopt;
    }

    result = FromC(plan);
    return Replica{next};
  }

 private:
  static AppendResult FromC(quorumkit_append_result result) {
    return {.hard_state = result.hard_state,
            .last_log = FromC(result.last_log),
            .accepted = result.accepted,
            .keep = result.keep,
            .skip = result.skip,
            .committed = result.committed};
  }

  explicit Replica(quorumkit_replica* replica) : replica_{replica, quorumkit_replica_destroy} {}

  static quorumkit_log_position ToC(LogPosition position) { return {position.term, position.index}; }

  static LogPosition FromC(quorumkit_log_position position) { return {position.term, position.index}; }

  static Status FromC(quorumkit_status status) {
    return {.hard_state = status.hard_state,
            .last_log = FromC(status.last_log),
            .role = status.role,
            .pre_vote_term = status.pre_vote_term,
            .pre_vote_round = status.pre_vote_round};
  }

  static quorumkit_configuration ToC(ConfigurationView configuration) {
    return {configuration.voters.data(), configuration.voters.size(), configuration.old_voters.data(),
            configuration.old_voters.size()};
  }

  std::unique_ptr<quorumkit_replica, decltype(&quorumkit_replica_destroy)> replica_;
};

}  // namespace quorumkit

#endif
