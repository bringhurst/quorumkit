// Can Alice still verify her first receipt after every voter closes?
// Give the worker a fixed Paxos policy and an application checker.
// No journal, acceptor identity or live read ticket crosses this boundary.
#pragma once

#include "quorumkit/paxos/driver.hpp"
#include "receipt.hpp"

namespace quorumkit::backup {

using CheckpointGroup = std::variant<paxos::Options, paxos::FamilyOptions>;
using CheckBook = std::function<void(const paxos::SavedBook&)>;
class CheckpointJob;

class CheckpointArchive {
 public:
  explicit CheckpointArchive(CheckpointGroup group);
  PaxosGroup Enrollment() const { return enrollment_; }

  // Reserve the maximum record before asking a voter to pin its book.
  CheckpointJob Reserve(std::filesystem::path spool, Source source, Budget budget) const;
  Plan Prepare(const std::filesystem::path& spool, const Source& source, Budget budget, uint64_t captured_ms,
               Protection protection, Deadline deadline) const;

  // Call the application on a private state before returning a result or
  // writing a receipt. Neither call requires a voter or a queue.
  paxos::SavedBook Verify(const Plan& plan, Protection protection, Destination& remote, Deadline deadline,
                          const CheckBook& check) const;
  Receipt Confirm(const Inventory& inventory, const Plan& plan, Protection protection, Destination& remote,
                  Deadline deadline, const CheckBook& check) const;

 private:
  friend class CheckpointJob;
  void CheckSource(const Source& source) const;
  paxos::SavedBook Read(const Source& source, std::string_view record) const;
  CheckpointGroup group_;
  PaxosGroup enrollment_;
};

class CheckpointJob {
 public:
  // Accept the same application record from C++ or Java. A failure
  // releases the reservation and cannot be retried under another cut.
  void Finish(std::string record, const CheckBook& check);

 private:
  friend class CheckpointArchive;
  CheckpointJob(CheckpointArchive archive, std::filesystem::path spool, Source source, Budget budget);
  CheckpointArchive archive_;
  std::filesystem::path spool_;
  Source source_;
  storage::File lease_;
};

}  // namespace quorumkit::backup
