// Which fee book may A use to start a new group? The operator fences
// the old group and reserves one private directory for this target.
// Record the decision there before downloading any application data.
#pragma once

#include "receipt.hpp"

namespace quorumkit::backup::recovery {

// Keep this ticket with the independent approval. A checksum detects
// a changed file. The operator controls access and prevents rollback.
struct Ticket {
  std::string owner;
  uint64_t generation;
  Digest decision;
};

struct Approval {
  Receipt source;
  std::string instance;
  std::string group;
  std::vector<std::string> roster;  // Seed, first learner, second learner.
  std::string owner;
  uint64_t generation;

  // References to the operator's durable records. Include unknown calls
  // and missing intervals in the loss review. A timeout proves no fence.
  std::string authorization;
  std::string fences;
  std::string losses;

  Ticket Issue(const std::filesystem::path& workspace) const;
};

class Claim final {
 public:
  // Provision one empty workspace per target, outside any voter. Never
  // clone it or use two independent volumes to assign the same target.
  static Claim Create(const std::filesystem::path& workspace, const Approval& decision, Budget budget);
  static Claim Resume(const std::filesystem::path& workspace, const Ticket& ticket);

  const Approval& Decision() const { return decision_; }
  const std::filesystem::path& Root() const { return root_; }
  const Ticket& Authority() const { return ticket_; }

  // Check the lease, directory identity and approval before each change.
  void Check() const;
  void Reserve(Budget budget, uint64_t bytes, uint64_t blocks) const;

  // The worker authenticates every part and checks the saved results.
  // A completed local copy needs no provider when the seed host starts.
  void Download(Protection protection, Destination& archive, Budget budget, Deadline deadline,
                const CheckApplication& application) const;
  raft::peer::Generation Verified() const;

 private:
  friend class Seed;
  Claim(std::filesystem::path root, storage::File lease, Approval decision, Ticket ticket);

  std::filesystem::path root_;
  storage::File lease_;
  Approval decision_;
  Ticket ticket_;
  pid_t process_;
};

}  // namespace quorumkit::backup::recovery
