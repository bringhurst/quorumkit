// Can a second district send its book while the ferry holds the first?
// Give outgoing offers and incoming stages separate allowances.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

namespace quorumkit::raft::peer {

struct OfferLimits {
  size_t jobs;
  uint64_t bytes;
  uint32_t packet_copies;  // Include the native packet and the host's copies.
  uint32_t turn_ms;        // How long to give a waiting voter first choice.
};

struct OfferUsage {
  size_t jobs = 0;
  uint64_t bytes = 0;
  size_t peak_jobs = 0;
  uint64_t peak_bytes = 0;
  size_t waiting = 0;
};

class OfferPool {
  struct Voter;
  struct Permit;

 public:
  // Use a fresh owner for every open. Closing the voter gives up its
  // place in line. An old packet can still hold its own reservation.
  using Owner = std::shared_ptr<Voter>;
  using Credit = std::shared_ptr<const Permit>;

  // Use shared ticks only for voters on one virtual timeline. Live
  // owners can have different origins for their own election timers.
  enum class Clock { kMonotonic, kSharedTicks };
  explicit OfferPool(OfferLimits limits, Clock clock = Clock::kMonotonic);

  // A sender can wait for a receiver in the same process. They must
  // never wait on each other for the last slot in a shared pool.
  enum class Direction { kSend, kReceive };
  Owner Attach(Direction direction) const;

  // Neither another admission nor an unfinished transfer can block this call.
  Credit Try(const Owner& owner, size_t image, size_t packet, uint64_t owner_ms) const;
  // No selector or slot ownership. A sample that races a change can
  // return empty. Leave the next sample to the caller.
  std::optional<OfferUsage> Usage() const noexcept;

 private:
  struct Ledger;
  std::shared_ptr<Ledger> ledger_;
};

// Keep the place in line and the ledger together for one voter open.
class OfferLane {
 public:
  OfferLane(const OfferPool& pool, OfferPool::Direction direction) : pool_(pool), owner_(pool.Attach(direction)) {}

  OfferPool::Credit Try(size_t image, size_t packet, uint64_t now) const {
    return pool_.Try(owner_, image, packet, now);
  }

 private:
  OfferPool pool_;
  OfferPool::Owner owner_;
};

}  // namespace quorumkit::raft::peer
