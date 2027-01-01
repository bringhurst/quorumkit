// Keep the reservation independent of the voter and the pool handle.
#pragma once

#include "capture_lease.hpp"
#include "quorumkit/raft/capture.h"

struct quorumkit_raft_capture_pool {
  quorumkit::raft::peer::CapturePool pool;
};

struct quorumkit_raft_capture_ticket {
  quorumkit_raft_capture_ticket(uint64_t owner, quorumkit::raft::peer::CaptureLease job)
      : instance(owner), credit(job.KeepCredit()), lease(std::move(job)) {}

  uint64_t instance;
  // Publication consumes the lease. Only the host knows when it has
  // released the frozen copy, encoded state and scratch buffers.
  std::shared_ptr<const quorumkit::raft::peer::CapturePool::Permit> credit;
  std::optional<quorumkit::raft::peer::CaptureLease> lease;
};

namespace quorumkit::raft::peer {

SnapshotPolicy Policy(const quorumkit_raft_snapshot_policy& limits);
CaptureRequest Request(const quorumkit_raft_capture_request& request);
quorumkit_raft_peer_result Admission(uint64_t instance, CaptureAdmission result, quorumkit_raft_capture_admission& out);

}  // namespace quorumkit::raft::peer
