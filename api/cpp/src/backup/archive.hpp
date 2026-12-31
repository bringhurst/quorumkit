// A saved 7, then 9. Which cut can Alice recover at a second site?
// A local plan names the expected objects. Only a complete read-back
// can confirm publication at the destination.
#pragma once

#include <vector>

#include "protection.hpp"
#include "queue.hpp"

namespace quorumkit::backup {

struct Plan {
  Source source;
  std::string key_reference;
  uint64_t captured_ms;  // UTC milliseconds since the Unix epoch at the source.
  raft::LogPosition cut;
  uint64_t image_bytes;
  Digest manifest;
};

// Prepare all protected bytes on the worker's volume. Reopening the
// same job checks the saved objects and reuses their exact nonces.
Plan Prepare(const std::filesystem::path& spool, const Source& source, Budget budget, uint64_t captured_ms,
             Protection protection, Deadline deadline);

// One owner drives a transfer. The destination must live through all
// steps. Check cancellation between creates. If the final create may
// have reached the destination, reconciliation can only read that key.
class Transfer {
 public:
  enum class Phase { kParts, kManifest, kUncertain, kReconcile, kPublished, kCanceled };

  Transfer(const std::filesystem::path& spool, Plan plan, Protection protection, Destination& destination,
           Deadline deadline);
  void Step(Deadline deadline);
  void Cancel();
  Phase Next() const { return phase_; }
  uint32_t VerifiedParts() const { return verified_; }

 private:
  Plan plan_;
  Destination& destination_;
  std::unique_ptr<Destination> outbox_;
  std::vector<Digest> parts_;
  std::string manifest_;
  uint32_t verified_ = 0;
  Phase phase_ = Phase::kParts;
};

// Reopen the prepared objects and create the manifest last. Keep the
// job until the operator has saved its receipt outside this volume.
void Upload(const std::filesystem::path& spool, const Plan& plan, Protection protection, Destination& destination,
            Deadline deadline);

// Restore into private memory using a trusted plan. No voter or source
// directory is needed. Check the application and retry table separately.
raft::peer::Generation Verify(const Plan& plan, Protection protection, Destination& destination, Deadline deadline);

}  // namespace quorumkit::backup
