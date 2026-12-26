#include "log.hpp"

#include <stdexcept>
#include <utility>

#include "batch.hpp"

namespace quorumkit::paxos::journal {

void Log::Create() {
  if (store_.Load()) {
    throw std::logic_error("Paxos journal already in use");
  }

  Publish({1, 1, 0}, EncodeGeneration(group_, group_.Format(), 1, {}, {}));
}

Generation Log::Reopen() {
  const auto saved = store_.Load();
  if (!saved) {
    throw std::runtime_error("Missing Paxos journal");
  }

  const auto& cursor = saved->cursor;
  if (!quorumkit_paxos_cursor_valid(cursor) || cursor.bytes != saved->segment.size()) {
    throw std::runtime_error("Invalid Paxos journal length or sequence");
  }

  auto base = RecoverGeneration(group_, group_.Format(), saved->base);
  if (base.number != cursor.base) {
    throw std::runtime_error("Wrong Paxos base generation");
  }

  auto disk = Replay(group_, std::move(base), cursor.sequence, saved->segment);
  cursor_ = cursor;
  return disk;
}

Journal::Cursor Log::Plan(size_t size) const {
  Journal::Cursor next;
  if (!quorumkit_paxos_plan_save(cursor_, size, &next)) {
    throw std::overflow_error("Paxos journal position exhausted");
  }

  return next;
}

void Log::Publish(Journal::Cursor next, std::string data) {
  store_.Save({next, std::move(data)});
  cursor_ = next;
}

void Log::Install(const Checkpoint& copy, const Disk& disk) {
  const auto next = Plan(0);
  Publish(next, EncodeGeneration(group_, group_.Format(), next.base, copy, disk));
}

void Log::Append(const Checkpoint& copy, const Disk& disk, auto encode) {
  // Ask Lean for a legal batch number before encoding any votes. Even
  // the shortest promise needs 96 bytes. A full segment has no next
  // batch number. The new base already includes this change.
  auto next = Plan(96);
  if (next.bytes != 0) {
    auto batch = encode(Revision{next.base, next.sequence});
    next = Plan(batch.size());
    if (next.bytes != 0) {
      Publish(next, std::move(batch));
      return;
    }
  }

  Publish(next, EncodeGeneration(group_, group_.Format(), next.base, copy, disk));
}

void Log::Promise(const Checkpoint& copy, const Disk& disk) {
  Append(copy, disk, [&](Revision next) { return EncodePromise(group_, next, disk.promised); });
}

void Log::Accept(const Checkpoint& copy, const Disk& disk, Slot first, Slot last) {
  Append(copy, disk, [&](Revision next) { return EncodeVotes(group_, next, disk, first, last); });
}

}  // namespace quorumkit::paxos::journal
