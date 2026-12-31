// Expire one approved generation on an offline directory volume. Close
// publishers, restore readers and the gateway first. Never infer consent
// from a missing listing or a missed check.
#pragma once

#include "expiry.hpp"

namespace quorumkit::backup {

struct Consent {
  Digest review;
  Receipt selected;
  std::string approval;  // Reference to the independent operator decision.
};

// Use a separate maintenance identity. Keep the site offline and fence
// other publishers until the last step, including after a process exit.
// The operator freezes the policy and holds under that same authority.
class Removal final {
 public:
  enum class Phase { kRetire, kManifest, kParts, kDone, kStopped };

  // Check the original inventory and protections under exclusive leases.
  // Save the exact plan before changing any discovery or object name.
  Removal(const Inventory& inventory, const std::filesystem::path& site, const Retention& policy,
          const Consent& consent, Deadline deadline);

  Phase Next() const { return phase_; }
  void Step(Deadline deadline);

 private:
  storage::File inventory_;
  storage::File site_;
  storage::File job_;
  Plan plan_;
  pid_t process_;
  Phase phase_ = Phase::kRetire;
  uint32_t part_ = 0;
  uint32_t count_ = 0;
};

}  // namespace quorumkit::backup
