// B has installed the book at 7. A lost the reply and sent it again.
// Count both offers and one publication. Activation belongs to the host.
#pragma once

#include <cstdint>

#include "quorumkit/raft/peer.h"
#include "quorumkit/raft/snapshot.hpp"

namespace quorumkit::raft::peer {

// All counters start at zero on each open. The latest offer can already
// be covered while the previous install still explains the log edit.
struct Installations {
  enum class Outcome : uint8_t {
    kNone = QUORUMKIT_RAFT_OFFER_NONE,
    kChecking = QUORUMKIT_RAFT_OFFER_CHECKING,
    kRefused = QUORUMKIT_RAFT_OFFER_REFUSED,
    kCovered = QUORUMKIT_RAFT_OFFER_COVERED,
    kFailed = QUORUMKIT_RAFT_OFFER_FAILED,
    kReady = QUORUMKIT_RAFT_OFFER_READY,
  };
  enum class Publication : uint8_t {
    kNone = QUORUMKIT_RAFT_INSTALL_NOT_WRITTEN,
    kUnchanged = QUORUMKIT_RAFT_INSTALL_UNCHANGED,
    kUncertain = QUORUMKIT_RAFT_INSTALL_UNCERTAIN,
    kPublished = QUORUMKIT_RAFT_INSTALL_PUBLISHED,
  };

  uint64_t offers = 0;
  uint64_t image_bytes = 0;
  uint64_t refused = 0;
  uint64_t covered = 0;
  uint64_t validated = 0;
  uint64_t published = 0;
  uint64_t ready = 0;

  LogPosition latest{};
  Outcome outcome = Outcome::kNone;
  Publication publication = Publication::kNone;
  InstallProgress edits;

  void Offer(LogPosition cut, uint64_t bytes) noexcept {
    Count(offers);
    Count(image_bytes, bytes);
    latest = cut;
    // A failed allocation can stop the voter before the candidate exists.
    outcome = Outcome::kFailed;
  }

  void Validated() noexcept {
    Count(validated);
    // Only a completed install can replace this outcome. A storage
    // exception can leave the owner without a usable driver view.
    outcome = Outcome::kFailed;
    publication = Publication::kNone;
    edits = {};
  }

  void Published(const SnapshotPublication& result) noexcept {
    if (!result.published) {
      publication = Publication::kUnchanged;
    } else if (result.error) {
      publication = Publication::kUncertain;
    } else {
      publication = Publication::kPublished;
      Count(published);
    }
  }

  void Replied(bool success, bool loaded) noexcept {
    if (!success) {
      Count(refused);
      outcome = Outcome::kRefused;
    } else if (!loaded) {
      // An immediate success or an install overtaken by a commit needs no load.
      Count(covered);
      outcome = Outcome::kCovered;
    } else {
      Count(ready);
      outcome = Outcome::kReady;
    }
  }

 private:
  static void Count(uint64_t& total, uint64_t amount = 1) noexcept {
    total = UINT64_MAX - total < amount ? UINT64_MAX : total + amount;
  }
};

}  // namespace quorumkit::raft::peer
