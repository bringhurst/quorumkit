// The two byte views leave the native stack so every host can run its
// own decoder before the next disk operation. Only Publish moves a seed.
#include "quorumkit/raft/seed.h"

#ifdef QUORUMKIT_RAFT_BACKUP
#include <cstring>
#include <thread>

#include "../../backup/seed.hpp"
#include "membership.hpp"
#endif

using Result = quorumkit_raft_seed_result;

#ifdef QUORUMKIT_RAFT_BACKUP
namespace recovery = quorumkit::backup::recovery;

struct quorumkit_raft_seed {
  const std::thread::id owner = std::this_thread::get_id();
  recovery::Seed job;
  recovery::SeedReceipt receipt;

  quorumkit_raft_seed(recovery::Claim claim, recovery::SeedRequest request)
      : job(std::move(claim), std::move(request)) {}
};

namespace {

template <class Action>
Result Run(Action action) {
  try {
    action();
    return QUORUMKIT_RAFT_SEED_OK;
  } catch (const std::logic_error&) {
    return QUORUMKIT_RAFT_SEED_INVALID;
  } catch (const std::system_error& failure) {
    if (failure.code() == std::errc::resource_unavailable_try_again) return QUORUMKIT_RAFT_SEED_BUSY;
    if (failure.code() == std::errc::no_space_on_device) return QUORUMKIT_RAFT_SEED_FULL;
    return QUORUMKIT_RAFT_SEED_REVIEW;
  } catch (...) {
    // The directory may already have moved. Never turn an uncertain
    // seed publication into permission to create a second voter.
    return QUORUMKIT_RAFT_SEED_REVIEW;
  }
}

quorumkit_raft_bytes Borrow(std::string_view state) {
  return {reinterpret_cast<const uint8_t*>(state.data()), state.size()};
}

}  // namespace

Result quorumkit_raft_seed_open(const quorumkit_raft_seed_options* options, quorumkit_raft_seed** out,
                                quorumkit_raft_bytes* source) {
  using quorumkit::raft::peer::Name;
  if (!options || !out || !source) return QUORUMKIT_RAFT_SEED_INVALID;
  const auto& [path, owner, generation, digest, group, local, format, bytes, reserve] = *options;
  if (!path || !*path || strnlen(path, 4097) > 4096 || !Name(owner) || !generation || !digest.data ||
      digest.size != quorumkit::backup::Digest{}.size() || !Name(group) || !Name(local) || !Name(format) || !bytes ||
      !reserve) {
    return QUORUMKIT_RAFT_SEED_INVALID;
  }

  return Run([&] {
    recovery::Ticket ticket{owner, generation, {}};
    std::memcpy(ticket.decision.data(), digest.data, digest.size);
    recovery::SeedRequest request{group, local, format, {bytes, reserve}};
    auto seed = std::make_unique<quorumkit_raft_seed>(recovery::Claim::Resume(path, ticket), std::move(request));
    *source = Borrow(seed->job.Source().state);
    *out = seed.release();
  });
}

Result quorumkit_raft_seed_reopen(quorumkit_raft_seed* seed, quorumkit_raft_seed_mode mode,
                                  quorumkit_raft_bytes* restored) {
  if (!seed || seed->owner != std::this_thread::get_id() || !restored ||
      (mode != QUORUMKIT_RAFT_SEED_CREATE && mode != QUORUMKIT_RAFT_SEED_RESUME)) {
    return QUORUMKIT_RAFT_SEED_INVALID;
  }

  return Run([&] {
    using Mode = recovery::Seed::Mode;
    seed->job.Begin(mode == QUORUMKIT_RAFT_SEED_CREATE ? Mode::kCreate : Mode::kResume);
    seed->job.Build();
    *restored = Borrow(seed->job.Reopen());
  });
}

Result quorumkit_raft_seed_publish(quorumkit_raft_seed* seed, quorumkit_raft_seed_receipt* receipt) {
  if (!seed || seed->owner != std::this_thread::get_id() || !receipt) return QUORUMKIT_RAFT_SEED_INVALID;
  return Run([&] {
    seed->receipt = seed->job.Publish();
    const auto& [source, from, target, to] = seed->receipt;
    *receipt = {{source.c_str(), {from.term, from.index}}, {target.c_str(), {to.term, to.index}}};
  });
}

void quorumkit_raft_seed_close(quorumkit_raft_seed* seed) { delete seed; }

#else

Result quorumkit_raft_seed_open(const quorumkit_raft_seed_options*, quorumkit_raft_seed**, quorumkit_raft_bytes*) {
  return QUORUMKIT_RAFT_SEED_UNAVAILABLE;
}

Result quorumkit_raft_seed_reopen(quorumkit_raft_seed*, quorumkit_raft_seed_mode, quorumkit_raft_bytes*) {
  return QUORUMKIT_RAFT_SEED_UNAVAILABLE;
}

Result quorumkit_raft_seed_publish(quorumkit_raft_seed*, quorumkit_raft_seed_receipt*) {
  return QUORUMKIT_RAFT_SEED_UNAVAILABLE;
}

void quorumkit_raft_seed_close(quorumkit_raft_seed*) {}

#endif
