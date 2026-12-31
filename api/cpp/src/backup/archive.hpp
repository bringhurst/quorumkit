// A saved 7, then 9. Which cut can Alice recover at a second site?
// A local plan names the expected objects. Only a complete read-back
// can confirm publication at the destination.
#pragma once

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

// Reopen the prepared objects and create the manifest last. Keep the
// job until the operator has saved its receipt outside this volume.
void Upload(const std::filesystem::path& spool, const Plan& plan, Protection protection, Destination& destination,
            Deadline deadline);

// Restore into private memory using a trusted plan. No voter or source
// directory is needed. Check the application and retry table separately.
raft::peer::Generation Verify(const Plan& plan, Protection protection, Destination& destination, Deadline deadline);

}  // namespace quorumkit::backup
