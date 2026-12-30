#pragma once

#include "quorumkit/raft/driver.hpp"
#include "quorumkit/raft/peer.h"

namespace quorumkit::raft::peer {

bool Name(const char* name);
bool CopyVoters(quorumkit_raft_peer_names names, std::vector<std::string>& voters);
std::error_code CopyGuard(const quorumkit_raft_membership& expected, MembershipView& guard);

enum class Edit { kAdd, kRemove };

// A asks who can vote while B catches up. Keep the read separate from
// the change so its answer can show both the current list and A's target.
class Membership final {
 public:
  std::error_code Read(Driver& driver, TimeMs now, uint64_t term);
  uint64_t read_number() const { return reads_; }
  quorumkit_raft_peer_result CheckRead(const Driver& driver, uint64_t number, quorumkit_raft_membership& out);

  std::error_code Change(Driver& driver, TimeMs now, const quorumkit_raft_membership& expected, Edit edit,
                         const char* name);
  uint64_t change_number() const { return changes_; }
  void Observe(const ReplicaView& view);
  quorumkit_raft_peer_result CheckChange(uint64_t number, const std::string& group,
                                         quorumkit_raft_commit_position& out) const;

 private:
  uint64_t reads_ = 0;
  MembershipRead read_;
  MembershipView answer_;
  std::vector<const char*> voters_;
  std::vector<const char*> old_;
  std::vector<const char*> goal_;
  std::optional<quorumkit_raft_membership> result_;

  uint64_t changes_ = 0;
  uint64_t term_ = 0;
  std::vector<std::string> target_;
  quorumkit_raft_peer_result status_ = QUORUMKIT_RAFT_PEER_UNKNOWN;
  uint64_t index_ = 0;
};

}  // namespace quorumkit::raft::peer
