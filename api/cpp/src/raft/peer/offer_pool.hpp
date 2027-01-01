// Can a second district send its book while the ferry holds the first?
// Reserve the image read and each packet copy before opening the image.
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
  uint32_t turn_ms;        // How long to give a waiting sender first choice.
};

struct OfferUsage {
  size_t jobs = 0;
  uint64_t bytes = 0;
  size_t peak_jobs = 0;
  uint64_t peak_bytes = 0;
  size_t waiting = 0;
};

struct OfferPermit {
  uint64_t bytes;
};

class OfferPool {
 public:
  // Use a fresh sender for every open. Closing the voter gives up its
  // place in line. An old packet can still hold its own reservation.
  struct Sender {};
  using Owner = std::shared_ptr<const Sender>;
  using Credit = std::shared_ptr<const OfferPermit>;

  // Use shared ticks only for voters on one virtual timeline. Live
  // owners can have different origins for their own election timers.
  enum class Clock { kMonotonic, kSharedTicks };
  explicit OfferPool(OfferLimits limits, Clock clock = Clock::kMonotonic);

  // Neither another admission nor an unfinished transfer can block this call.
  Credit Try(const Owner& owner, size_t image, size_t packet, uint64_t owner_ms) const;
  std::optional<OfferUsage> Usage() const noexcept;

 private:
  struct Ledger;
  std::shared_ptr<Ledger> ledger_;
};

}  // namespace quorumkit::raft::peer
