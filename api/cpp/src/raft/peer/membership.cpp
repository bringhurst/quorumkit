#include "membership.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

#include "../peer_ids.hpp"
#include "profile.hpp"

// When can A take B offline? The joint entry already names the new
// voters. Wait for the final list to apply before returning its position.
// See Raft §6 and Ongaro's thesis §§4.2.1 and 4.3.
namespace quorumkit::raft::peer {
namespace {

quorumkit_raft_peer_names Borrow(std::vector<const char*>& pointers, const std::vector<std::string>& names) {
  pointers.clear();
  for (const auto& name : names) {
    pointers.push_back(name.c_str());
  }

  return {pointers.data(), pointers.size()};
}

}  // namespace

bool Name(const char* name) { return name && ValidName({name, strnlen(name, kName + 1)}); }

bool CopyVoters(quorumkit_raft_peer_names names, std::vector<std::string>& voters) {
  if (!names.names || !names.count || names.count > kVoters) {
    return false;
  }

  for (size_t i = 0; i < names.count; ++i) {
    if (!Name(names.names[i])) {
      return false;
    }

    voters.emplace_back(names.names[i]);
  }

  return detail::ValidPeers(voters);
}

std::error_code Membership::Read(Driver& driver, TimeMs now, uint64_t term) {
  if (reads_ == UINT64_MAX) {
    throw std::overflow_error("Raft membership reads exhausted");
  }

  MembershipRead read;
  if (auto ec = driver.BeginMembershipRead(now, term, read)) {
    return ec;
  }

  ++reads_;
  read_ = std::move(read);
  result_.reset();
  return {};
}

quorumkit_raft_peer_result Membership::CheckRead(const Driver& driver, uint64_t number,
                                                 quorumkit_raft_membership& out) {
  if (!number || number > reads_) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }
  if (number != reads_) {
    return QUORUMKIT_RAFT_PEER_STALE;
  }

  if (!result_) {
    const auto ec = driver.CheckMembershipRead(read_, answer_);
    if (ec == std::errc::resource_unavailable_try_again) {
      return QUORUMKIT_RAFT_PEER_PENDING;
    }
    if (ec == std::errc::operation_not_permitted) {
      return QUORUMKIT_RAFT_PEER_STALE;
    }
    if (ec) {
      throw std::system_error(ec);
    }

    result_ = {answer_.group.c_str(),
               answer_.term,
               answer_.applied,
               answer_.configuration_index,
               Borrow(voters_, answer_.voters.peers),
               Borrow(old_, answer_.voters.old_peers),
               answer_.target ? Borrow(goal_, *answer_.target) : quorumkit_raft_peer_names{}};
  }

  out = *result_;
  return QUORUMKIT_RAFT_PEER_OK;
}

std::error_code CopyGuard(const quorumkit_raft_membership& expected, MembershipView& guard) {
  if (!Name(expected.group) || !expected.term || !expected.applied || expected.configuration_index > expected.applied ||
      !CopyVoters(expected.voters, guard.voters.peers)) {
    return std::make_error_code(std::errc::invalid_argument);
  }
  if (expected.old_voters.count || expected.target.count) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  guard.group = expected.group;
  guard.term = expected.term;
  guard.applied = expected.applied;
  guard.configuration_index = expected.configuration_index;
  return {};
}

std::error_code Membership::Change(Driver& driver, TimeMs now, const quorumkit_raft_membership& expected, Edit edit,
                                   const char* name) {
  MembershipView guard;
  if (auto ec = CopyGuard(expected, guard)) {
    return ec;
  }

  auto target = guard.voters.peers;
  const auto found = std::ranges::find(target, name);
  if (edit == Edit::kAdd) {
    if (found != target.end() || target.size() == kVoters) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    target.emplace_back(name);
  } else {
    if (found == target.end() || target.size() == 1) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    target.erase(found);
  }

  if (changes_ == UINT64_MAX) {
    throw std::overflow_error("Raft voter changes exhausted");
  }
  if (auto ec = driver.ChangeVoters(now, guard, target)) {
    return ec;
  }

  // This event can expire the previous learner and admit the same
  // learner again. Give the new attempt its number before Observe runs.
  ++changes_;
  term_ = guard.term;
  target_ = std::move(target);
  status_ = QUORUMKIT_RAFT_PEER_PENDING;
  return {};
}

void Membership::Observe(const ReplicaView& view) {
  if (status_ != QUORUMKIT_RAFT_PEER_PENDING) {
    return;
  }
  if (view.term != term_) {
    status_ = QUORUMKIT_RAFT_PEER_UNKNOWN;
    return;
  }

  // Removing A can make it step down in the event that applies the
  // final entry. Remember that index before a snapshot can move it.
  if (!view.changing_voters && view.voters.old_peers.empty() && view.applied >= view.configuration_index) {
    index_ = view.configuration_index;
    status_ = view.voters.peers == target_ ? QUORUMKIT_RAFT_PEER_OK : QUORUMKIT_RAFT_PEER_UNKNOWN;
  } else if (view.role != Role::kLeader) {
    status_ = QUORUMKIT_RAFT_PEER_UNKNOWN;
  }
}

quorumkit_raft_peer_result Membership::CheckChange(uint64_t number, const std::string& group,
                                                   quorumkit_raft_commit_position& out) const {
  if (!number || number > changes_) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }
  if (number != changes_) {
    return QUORUMKIT_RAFT_PEER_UNKNOWN;
  }

  if (status_ == QUORUMKIT_RAFT_PEER_OK) {
    out = {group.c_str(), {term_, index_}};
  }
  return status_;
}

}  // namespace quorumkit::raft::peer
