// Did the new image reach disk? A failure before rename leaves the old
// cut in place. A directory sync error requires a fresh open to find out.
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include "quorumkit/raft/peer.h"
#include "quorumkit/raft/policy.hpp"
#include "quorumkit/raft/snapshot.hpp"

namespace quorumkit::raft::peer {

enum class SaveResult : uint8_t {
  kSaved = QUORUMKIT_RAFT_SAVE_COMPLETE,
  kNoReader = QUORUMKIT_RAFT_SAVE_NO_READER,
  kTooLarge = QUORUMKIT_RAFT_SAVE_TOO_LARGE,
  kRefused = QUORUMKIT_RAFT_SAVE_REFUSED,
  kSelectionFailed = QUORUMKIT_RAFT_SAVE_SELECTION_FAILED,
  kEncodingFailed = QUORUMKIT_RAFT_SAVE_ENCODING_FAILED,
  kUnchanged = QUORUMKIT_RAFT_SAVE_UNCHANGED,
  kUncertain = QUORUMKIT_RAFT_SAVE_UNCERTAIN,
  kPublishedIncomplete = QUORUMKIT_RAFT_SAVE_PUBLISHED_INCOMPLETE,
};

// owner_ms belongs to the event clock. The elapsed times measure real
// host work, even when a simulation advances its clock between events.
struct SnapshotSave {
  SaveResult result;
  SnapshotPlan::Action trigger;
  LogPosition cut{};
  uint64_t owner_ms;
  uint64_t state_bytes;
  uint64_t image_bytes = 0;  // The encoded record, before file framing.
  uint64_t elapsed_ns = 0;
  uint64_t encode_ns = 0;
  uint64_t publish_ns = 0;
};

// One owner writes and drains. Preserve the first records in a full
// batch and count every later attempt, including the last failed save.
struct SaveBatch {
  std::array<SnapshotSave, QUORUMKIT_RAFT_SAVE_CAPACITY> records{};
  std::size_t count = 0;
  uint64_t dropped = 0;
};

class SnapshotSaves {
 public:
  const std::optional<SnapshotSave>& Latest() const noexcept { return latest_; }
  SaveBatch Take() noexcept { return std::exchange(batch_, {}); }

  void Add(SnapshotSave save) noexcept {
    latest_ = save;
    if (batch_.count < batch_.records.size()) {
      batch_.records[batch_.count++] = save;
    } else if (batch_.dropped < UINT64_MAX) {
      ++batch_.dropped;
    }
  }

 private:
  SaveBatch batch_;
  std::optional<SnapshotSave> latest_;
};

// Each stage sets its failure outcome before calling code that can throw.
// Unwinding records the attempt without allocating or masking the error.
class SaveAttempt final {
 public:
  SaveAttempt(SnapshotSaves& saves, uint64_t now, uint64_t bytes, SnapshotPlan::Action trigger) noexcept
      : saves_(saves),
        save_{.result = SaveResult::kSelectionFailed, .trigger = trigger, .owner_ms = now, .state_bytes = bytes} {}
  SaveAttempt(const SaveAttempt&) = delete;
  SaveAttempt& operator=(const SaveAttempt&) = delete;

  ~SaveAttempt() {
    const auto end = Clock::now();
    if (save_.result == SaveResult::kEncodingFailed) save_.encode_ns = Elapsed(phase_, end);
    if (publishing_) save_.publish_ns = Elapsed(phase_, end);
    save_.elapsed_ns = Elapsed(start_, end);
    saves_.Add(save_);
  }

  void Encoding(LogPosition cut) noexcept {
    save_.cut = cut;
    save_.result = SaveResult::kEncodingFailed;
    phase_ = Clock::now();
  }

  void Publishing(uint64_t bytes) noexcept {
    const auto now = Clock::now();
    save_.encode_ns = Elapsed(phase_, now);
    save_.image_bytes = bytes;
    // Until the writer returns, the host cannot rule out a rename.
    save_.result = SaveResult::kUncertain;
    publishing_ = true;
    phase_ = now;
  }

  void Published(const SnapshotPublication& publication) noexcept {
    save_.publish_ns = Elapsed(phase_, Clock::now());
    publishing_ = false;
    if (!publication.published) {
      save_.result = SaveResult::kUnchanged;
    } else {
      save_.result = publication.error ? SaveResult::kUncertain : SaveResult::kPublishedIncomplete;
    }
  }

  void Result(SaveResult result) noexcept { save_.result = result; }

 private:
  using Clock = std::chrono::steady_clock;

  static uint64_t Elapsed(Clock::time_point start, Clock::time_point end) noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
  }

  SnapshotSaves& saves_;
  SnapshotSave save_;
  const Clock::time_point start_ = Clock::now();
  Clock::time_point phase_{};
  bool publishing_ = false;
};

}  // namespace quorumkit::raft::peer
