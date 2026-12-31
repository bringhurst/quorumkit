// Which position can the new group read? Check both the old application
// book and its fresh restore. A receipt names the two histories separately.
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <system_error>

#include "quorumkit/raft/peer.hpp"
#include "quorumkit/raft/seed.h"

namespace quorumkit::raft {

struct SeedOptions {
  std::filesystem::path workspace;
  std::string owner;
  uint64_t generation;
  std::array<uint8_t, 64> decision;  // From the independent approval ticket.
  std::string group;
  std::string local;
  std::string snapshot_format;
  uint64_t workspace_bytes;
  uint64_t reserve_bytes;
};

enum class SeedMode { kCreate, kResume };
enum class SeedCheck { kSource, kReopened };

struct SeedReceipt {
  Peer::CommitPosition source;
  Peer::CommitPosition target;
};

// Call on an isolated host after fencing the old group. Decode each view
// from empty state, including the saved results. False or an exception
// stops the attempt. Views last through the callback. After success open
// workspace/seed as an existing voter. Keep clients and effects disabled
// through both promotions, failover and application reconciliation.
[[nodiscard]] inline SeedReceipt RestoreSeed(const SeedOptions& options, SeedMode mode,
                                             const std::function<bool(SeedCheck, std::string_view)>& verify) {
  if (!verify || (mode != SeedMode::kCreate && mode != SeedMode::kResume)) {
    throw std::invalid_argument("Choose a seed operation and application verifier");
  }
  const auto check = [](quorumkit_raft_seed_result result) {
    switch (result) {
      case QUORUMKIT_RAFT_SEED_OK:
        return;
      case QUORUMKIT_RAFT_SEED_INVALID:
        throw std::invalid_argument("Invalid Raft seed request");
      case QUORUMKIT_RAFT_SEED_UNAVAILABLE:
        throw std::system_error(std::make_error_code(std::errc::operation_not_supported));
      case QUORUMKIT_RAFT_SEED_BUSY:
        throw std::system_error(std::make_error_code(std::errc::device_or_resource_busy));
      case QUORUMKIT_RAFT_SEED_FULL:
        throw std::system_error(std::make_error_code(std::errc::no_space_on_device));
      default:
        throw std::runtime_error("Inspect the recovery decision and seed store before resuming");
    }
  };
  const auto field = [](const std::string& name) {
    if (name.find('\0') != std::string::npos) throw std::invalid_argument("Unexpected zero byte in a seed field");
    return name.c_str();
  };

  const auto directory = options.workspace.string();
  const quorumkit_raft_seed_options request{field(directory),
                                            field(options.owner),
                                            options.generation,
                                            {options.decision.data(), options.decision.size()},
                                            field(options.group),
                                            field(options.local),
                                            field(options.snapshot_format),
                                            options.workspace_bytes,
                                            options.reserve_bytes};
  quorumkit_raft_seed* raw = nullptr;
  quorumkit_raft_bytes state;
  check(quorumkit_raft_seed_open(&request, &raw, &state));
  std::unique_ptr<quorumkit_raft_seed, decltype(&quorumkit_raft_seed_close)> job(raw, quorumkit_raft_seed_close);

  const auto accept = [&](SeedCheck phase) {
    const auto* data = reinterpret_cast<const char*>(state.data);
    if (!verify(phase, std::string_view(data, state.size))) throw std::runtime_error("Application refused the seed");
  };
  accept(SeedCheck::kSource);
  const auto start = mode == SeedMode::kCreate ? QUORUMKIT_RAFT_SEED_CREATE : QUORUMKIT_RAFT_SEED_RESUME;
  check(quorumkit_raft_seed_reopen(job.get(), start, &state));
  accept(SeedCheck::kReopened);

  quorumkit_raft_seed_receipt result;
  check(quorumkit_raft_seed_publish(job.get(), &result));
  const auto copy = [](const quorumkit_raft_commit_position& cut) {
    return Peer::CommitPosition{cut.group, {cut.position.term, cut.position.index}};
  };
  return {copy(result.source), copy(result.target)};
}

}  // namespace quorumkit::raft
