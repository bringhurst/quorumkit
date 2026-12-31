// Alice asked for B to join and lost the reply. Can she ask again?
// Keep the original intent on the operator's disk. Only a fresh read
// of the applied lists can settle a change with a missing receipt.
#pragma once

#include "seed.hpp"

namespace quorumkit::backup::recovery {

// Starting a learner includes checking the identity on its own disk.
// On restart reuse that disk. Only Raft can finish a joint change.
enum class Action : uint8_t {
  kStartFirst,
  kPromoteFirst,
  kStartSecond,
  kPromoteSecond,
  kStopSeed,
  kReturnSeed,
  kReconcile,
  kRelease,
  kFinished
};

struct Application {
  std::string peer;
  uint64_t applied;
  Digest book;  // Canonical state and saved results during the closed drill.
};

// Read membership through the current leader. Then read the named
// applications through that position. Use fresh observations on resume.
struct Reading {
  std::string leader;
  raft::MembershipView view;
  std::vector<Application> ready;
};

struct Evidence {
  // Name the durable host record for this action. Include the learner
  // identity, fence result, reconciliation or route receipt as applicable.
  std::string record;
  std::optional<raft::LogPosition> change;  // Empty after a lost promotion reply.
};

enum class Review { kConfirmed, kWait, kInspect };

class Controller final {
 public:
  // Provision exactly one independent private directory per decision.
  // Keep it available while the seed is down. The host authenticates
  // reports and fences the previous controller before taking this lease.
  static Controller Create(const std::filesystem::path& directory, const Claim& claim, Budget budget);
  static Controller Resume(const std::filesystem::path& directory, const Ticket& ticket, Budget budget);

  Action Next() const;
  bool Pending() const;
  bool Released() const;
  std::optional<Reading> Intent() const;
  std::optional<Evidence> Result(Action action) const;

  // Call once before the external action. Pass this same view to the
  // guarded voter change. A pending intent permits only review.
  void Begin(Action action, const Reading& before);
  Review Finish(Action action, const Reading& after, const Evidence& evidence);

 private:
  struct Enrollment {
    Ticket ticket;
    std::string group;
    std::vector<std::string> roster;
    raft::LogPosition seed;
    Digest book;
  };

  struct Entry {
    Action action;
    Reading reading;
    std::optional<Evidence> result;
  };

  Controller(std::filesystem::path directory, storage::File lease, Budget budget, Enrollment enrollment);
  static Action NextAction(size_t records);
  void Check() const;
  Review Validate(const Entry& event) const;
  void Save(Entry entry);
  std::string Encode() const;

  std::filesystem::path directory_;
  storage::File lease_;
  Budget budget_;
  Enrollment enrollment_;
  std::vector<Entry> history_;
  pid_t process_;
  bool stopped_ = false;
};

}  // namespace quorumkit::backup::recovery
