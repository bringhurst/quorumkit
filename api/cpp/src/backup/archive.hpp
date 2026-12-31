// A saved 7, then 9. Which cut can Alice recover at a second site?
// A local plan names the expected objects. Only a complete read-back
// can confirm publication at the destination.
#pragma once

#include <variant>
#include <vector>

#include "protection.hpp"
#include "queue.hpp"

namespace quorumkit::backup {

// The two tables of 64 masks, instance, names and framing fit in 2 KiB
// beyond the 8 MiB state limit. Check the reservation against both.
inline constexpr uint64_t kCheckpointRecord = 8 * 1024 * 1024 + 2048;

// The policy fingerprint covers the group, size and both counts or
// both mask tables. A Paxos slot has no Raft term.
struct CheckpointCut {
  uint64_t slot;
  uint64_t results_from;
  Digest policy;
};

// A stock file set keeps its own roster, names and lengths. The mapping
// precedes the concatenated payloads in the authenticated byte stream.
inline constexpr uint64_t kFilePayload = uint64_t{1} << 40;
inline constexpr uint64_t kFileMapping = 17 << 20;

struct FileCut {
  uint64_t term;
  uint64_t index;
  uint64_t payload_bytes;
  uint32_t files;
  Digest mapping;
};

using Cut = std::variant<raft::LogPosition, CheckpointCut, FileCut>;

struct Plan {
  Source source;
  std::string key_reference;
  uint64_t captured_ms;  // UTC milliseconds since the Unix epoch at the source.
  Cut cut;
  uint64_t image_bytes;
  Digest manifest;

  // Compare positions only after matching the protocol and enrollment.
  uint64_t Through() const;
  void Check() const;
};

using CheckApplication = std::function<void(const raft::peer::ImageView&)>;

// Check the same image that will reach the worker's volume. Reopening
// the job checks the saved objects and reuses their exact nonces.
Plan Prepare(const std::filesystem::path& spool, const Source& source, Budget budget, uint64_t captured_ms,
             Protection protection, Deadline deadline, const CheckApplication& application = {});

struct Target {
  std::string name;
  Destination& objects;
  Budget budget;
};

// One owner drives a transfer. The destination must live through all
// steps. Check cancellation between creates. If the final create may
// have reached the destination, reconciliation can only read that key.
class Transfer {
 public:
  enum class Phase { kParts = 1, kManifest, kUncertain, kReconcile, kPublished, kCanceled, kStopped };

  Transfer(const std::filesystem::path& spool, Plan plan, Protection protection, Target target, Deadline deadline);
  void Step(Deadline deadline);
  void Cancel();
  Phase Next() const { return phase_; }
  uint32_t VerifiedParts() const { return verified_; }

 private:
  void Resume();
  void Save(Phase next, uint32_t parts);

  std::filesystem::path spool_;
  Plan plan_;
  Target target_;
  storage::File owner_{-1};
  std::unique_ptr<Destination> outbox_;
  std::vector<Digest> parts_;
  std::string manifest_;
  uint32_t verified_ = 0;
  uint32_t rechecked_ = 0;
  Phase phase_ = Phase::kParts;
};

// Reopen the prepared objects and create the manifest last. Keep the
// job until the operator has saved its receipt outside this volume.
void Upload(const std::filesystem::path& spool, const Plan& plan, Protection protection, Target target,
            Deadline deadline);

// Restore into private memory using a trusted plan. No voter or source
// directory is needed. Check the application and retry table separately.
raft::peer::Generation Verify(const Plan& plan, Protection protection, Destination& destination, Deadline deadline);

}  // namespace quorumkit::backup
