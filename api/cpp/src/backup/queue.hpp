// Can the archive worker finish copying 7 after the voter saves 9?
// Reserve space before taking a reader. Give the worker its own bytes.
#pragma once

#include <filesystem>
#include <optional>

#include "../storage/file.hpp"
#include "endpoint.hpp"

namespace quorumkit::backup {

struct Source {
  std::string instance;  // One lifetime of the group, from the enrollment record.
  std::string job;       // Unique within this queue. Never reuse after a failed copy.
  std::string group;
  std::string format;
  uint64_t minimum;  // Inclusive index or slot in this enrolled source.
};

struct Budget {
  uint64_t queue_bytes;
  uint64_t reserve_bytes;  // Must still be available after this copy.
};

// The numbers refer to the same queue or volume at the reservation
// check. Required includes space for allocation rounding.
struct InsufficientSpace final : std::system_error {
  InsufficientSpace(uint64_t need, uint64_t left)
      : std::system_error(std::make_error_code(std::errc::no_space_on_device)), required(need), available(left) {}
  uint64_t required;
  uint64_t available;
};

// One writer per private spool. Provision the spool outside the voter
// directory and coordinate other users of the same volume separately.
class Copy final {
 public:
  enum class Phase { kReserved, kPinned, kCopied, kReady, kNotReady, kFailed };

  // Run on the local worker. Refuse a full queue or an existing job
  // before asking the owner for a snapshot.
  Copy(std::filesystem::path spool, Source source, Budget budget);
  Copy(const Copy&) = delete;
  Copy& operator=(const Copy&) = delete;

  // Run on the voter owner after application callbacks finish. False
  // means the requested cut is still ahead of the published image.
  [[nodiscard]] bool Pin(raft::peer::Endpoint& voter);

  // Hand ownership back to the worker. Copy and sync the image first,
  // then publish the ready record. No step calls the voter again.
  void Step();
  Phase Next() const { return phase_; }
  raft::LogPosition Position() const { return image_.value().view.snapshot.position; }

 private:
  std::filesystem::path spool_;
  Source source_;
  storage::File lease_;
  Phase phase_ = Phase::kReserved;
  std::optional<raft::peer::Generation> image_;
  std::string ready_;
};

// Hold one reservation while writing protected retry parts alongside
// the detached image. Release it before starting any remote operation.
storage::File ReserveParts(const std::filesystem::path& spool, const Source& source, Budget budget, uint64_t bytes,
                           uint64_t objects);

// Read one named local copy. A private job without a ready record has
// no result. The caller must still verify the application's saved results.
std::optional<raft::peer::Generation> OpenReady(const std::filesystem::path& spool, const Source& expected);

}  // namespace quorumkit::backup
