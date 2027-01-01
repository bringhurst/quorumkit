// Translate local snapshot requests and keep one permit per admitted job.
#include "capture_host.hpp"

namespace quorumkit::raft::peer {
namespace {

uint8_t Outcome(Deferred::Reason reason) {
  using Reason = Deferred::Reason;
  switch (reason) {
    case Reason::kExpired:
      return QUORUMKIT_RAFT_CAPTURE_EXPIRED;
    case Reason::kContended:
      return QUORUMKIT_RAFT_CAPTURE_CONTENDED;
    case Reason::kRunning:
      return QUORUMKIT_RAFT_CAPTURE_RUNNING;
    case Reason::kFull:
      return QUORUMKIT_RAFT_CAPTURE_FULL;
    case Reason::kMemory:
      return QUORUMKIT_RAFT_CAPTURE_MEMORY;
    case Reason::kStaging:
      return QUORUMKIT_RAFT_CAPTURE_STAGING;
    case Reason::kUnknownSpace:
      return QUORUMKIT_RAFT_CAPTURE_UNKNOWN_SPACE;
    case Reason::kReserve:
      return QUORUMKIT_RAFT_CAPTURE_RESERVE;
    case Reason::kRate:
      return QUORUMKIT_RAFT_CAPTURE_PACED;
    case Reason::kClockLimit:
      return QUORUMKIT_RAFT_CAPTURE_CLOCK_LIMIT;
    case Reason::kBehind:
      return QUORUMKIT_RAFT_CAPTURE_BEHIND;
    case Reason::kBackoff:
      return QUORUMKIT_RAFT_CAPTURE_BACKOFF;
    case Reason::kReplay:
      return QUORUMKIT_RAFT_CAPTURE_REPLAY;
    case Reason::kInvalid:
      return 0;
  }
  return 0;
}

}  // namespace

SnapshotPolicy Policy(const quorumkit_raft_snapshot_policy& limits) {
  const auto limit = [](quorumkit_raft_snapshot_threshold value) {
    return value.enabled ? std::optional{value.value} : std::nullopt;
  };
  return {limit(limits.max_log_entries), limit(limits.max_log_bytes), limit(limits.max_age_ms), limits.min_gap};
}

CaptureRequest Request(const quorumkit_raft_capture_request& request) {
  return {Policy(request.policy),
          static_cast<SnapshotCheck>(request.check),
          {request.max_state_bytes, request.host_bytes, request.growth_bytes, request.block_bytes},
          request.minimum,
          request.deadline_ms,
          request.has_free_bytes ? std::optional{request.free_bytes} : std::nullopt,
          request.has_pool_ms ? std::optional{request.pool_ms} : std::nullopt,
          request.has_grace ? std::optional{request.grace} : std::nullopt};
}

quorumkit_raft_peer_result Admission(uint64_t instance, CaptureAdmission result,
                                     quorumkit_raft_capture_admission& out) {
  if (auto* lease = std::get_if<CaptureLease>(&result)) {
    const auto trigger = static_cast<uint8_t>(lease->Plan().action);
    const auto index = lease->Plan().usage.applied;
    // Allocate before changing out. A failed allocation releases the
    // private permit and leaves the caller with no ticket to close.
    auto* ticket = new quorumkit_raft_capture_ticket{instance, std::move(*lease)};
    out = {QUORUMKIT_RAFT_CAPTURE_RESERVED, trigger, index, 0, ticket};
    return QUORUMKIT_RAFT_PEER_OK;
  }

  if (const auto* wait = std::get_if<Deferred>(&result)) {
    const auto outcome = Outcome(wait->reason);
    if (!outcome) return QUORUMKIT_RAFT_PEER_INVALID;
    out = {outcome, 0, 0, wait->retry_ms.value_or(0), nullptr};
    return QUORUMKIT_RAFT_PEER_OK;
  }

  const auto& plan = std::get<SnapshotPlan>(result);
  using Action = SnapshotPlan::Action;
  switch (plan.action) {
    case Action::kUnchanged:
      out = {QUORUMKIT_RAFT_CAPTURE_UNCHANGED, 0, plan.usage.snapshot.index, 0, nullptr};
      break;
    case Action::kClockLimit:
      out = {QUORUMKIT_RAFT_CAPTURE_CLOCK_LIMIT, 0, 0, 0, nullptr};
      break;
    case Action::kWait:
      out = {QUORUMKIT_RAFT_CAPTURE_WAIT, 0, 0, plan.deadline_ms.value_or(0), nullptr};
      break;
    case Action::kMissingBytes:
      out = {QUORUMKIT_RAFT_CAPTURE_MISSING_BYTES, 0, 0, plan.deadline_ms.value_or(0), nullptr};
      break;
    default:
      return QUORUMKIT_RAFT_PEER_INVALID;
  }
  return QUORUMKIT_RAFT_PEER_OK;
}

}  // namespace quorumkit::raft::peer

quorumkit_raft_peer_result quorumkit_raft_capture_pool_open(const quorumkit_raft_capture_limits* limits,
                                                            quorumkit_raft_capture_pool** out) {
  if (!limits || !out) return QUORUMKIT_RAFT_PEER_INVALID;
  using namespace quorumkit::raft::peer;
  CaptureLimits config{limits->jobs, limits->memory_bytes, limits->staging_bytes, limits->reserve_bytes};
  if (limits->bytes_per_second || limits->burst_bytes) {
    config.rate = CaptureLimits::Rate{limits->bytes_per_second, limits->burst_bytes};
  }
  try {
    *out = new quorumkit_raft_capture_pool{CapturePool(config)};
    return QUORUMKIT_RAFT_PEER_OK;
  } catch (const std::bad_alloc&) {
    return QUORUMKIT_RAFT_PEER_BUSY;
  } catch (...) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }
}

void quorumkit_raft_capture_pool_close(quorumkit_raft_capture_pool* pool) { delete pool; }

void quorumkit_raft_capture_ticket_close(quorumkit_raft_capture_ticket* ticket) { delete ticket; }
