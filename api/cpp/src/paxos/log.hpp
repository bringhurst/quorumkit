#pragma once

#include "quorumkit/paxos/journal.hpp"
#include "records.hpp"

namespace quorumkit::paxos::journal {

// B's next vote fills the segment. Where should we look for that vote
// after a crash? Save the change in one batch or include it in a new
// base. The caller passes the local disk after making the change.
class Log {
 public:
  Log(const Group& group, Journal& store) : group_(group), store_(store) {}

  void Create();
  Generation Reopen();
  uint64_t Sequence() const { return cursor_.sequence; }

  void Promise(const Checkpoint& copy, const Disk& disk);
  void Accept(const Checkpoint& copy, const Disk& disk, Slot first, Slot last);
  void Install(const Checkpoint& copy, const Disk& disk);

 private:
  Journal::Cursor Plan(size_t size) const;
  void Publish(Journal::Cursor next, std::string data);
  void Append(const Checkpoint& copy, const Disk& disk, auto encode);

  const Group& group_;
  Journal& store_;
  Journal::Cursor cursor_{};
};

}  // namespace quorumkit::paxos::journal
