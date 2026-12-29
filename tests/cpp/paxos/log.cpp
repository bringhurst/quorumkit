#include "log.hpp"

#include <cassert>
#include <stdexcept>
#include <string>

#include "batch.hpp"
#include "notebook.hpp"

namespace quorumkit::paxos {
namespace {

using test::Reject;

// Does B's promise grow with the fee book? Change the number of votes,
// the cut and the state size independently. Count only the new bytes.
void Growth(const Group& group, Slot live, const Checkpoint& copy, size_t promise_bytes) {
  MemoryJournal store;
  journal::Log log(group, store);
  Reject<std::runtime_error>([&] { (void)log.Reopen(); });
  log.Create();
  Reject<std::logic_error>([&] { log.Create(); });

  Disk disk{1, {}};
  for (Slot i = 1; i <= live; ++i) {
    disk.accepted.emplace_hint(disk.accepted.end(), copy.cut + i, Vote{1, "Alice"});
  }
  log.Install(copy, disk);
  const auto base = store.Load()->base;

  disk.promised = 4;
  log.Promise(copy, disk);
  assert(store.Load()->segment.size() == promise_bytes);

  const auto slot = copy.cut + live + 1;
  disk.accepted.emplace(slot, Vote{4, std::string(64, 'x')});
  log.Accept(copy, disk, slot, slot);
  const auto votes = store.Load().value();
  assert(votes.base == base && votes.segment.size() == 2 * promise_bytes + 8 + 1 + 4 + 64);

  journal::Log restart(group, store);
  const auto saved = restart.Reopen();
  assert(saved.number == 4 && restart.Sequence() == saved.number);
  assert(saved.checkpoint.cut == copy.cut && saved.checkpoint.state == copy.state);
  assert(saved.suffix.promised == 4 && saved.suffix.accepted.size() == live + 1);
  assert(saved.suffix.accepted.at(slot).entry == disk.accepted.at(slot).entry);
}

void Rotate(bool promise) {
  const Group group(Options{"g", 0, {1, 1, 1}});
  MemoryJournal store;
  journal::Log log(group, store);
  log.Create();

  Disk disk;
  for (size_t i = 1; i <= journal::kMaxBatches; ++i) {
    disk.promised = i;
    log.Promise({}, disk);
  }
  assert(store.Load()->cursor.base == 1 && log.Sequence() == journal::kMaxBatches + 1);

  ++disk.promised;
  if (promise) {
    log.Promise({}, disk);
  } else {
    disk.accepted = {{1, {disk.promised, {}}}, {2, {disk.promised, ""}}, {3, {disk.promised, Marker{1}}}};
    log.Accept({}, disk, 1, 3);
  }

  assert(store.Load()->segment.empty() && store.Load()->cursor.base == journal::kMaxBatches + 2);
  journal::Log restart(group, store);
  const auto saved = restart.Reopen();
  assert(saved.number == log.Sequence() && saved.suffix.promised == disk.promised);
  assert(saved.suffix.accepted.size() == disk.accepted.size());
  for (const auto& [slot, vote] : disk.accepted) {
    const auto& back = saved.suffix.accepted.at(slot);
    assert(back.ballot == vote.ballot && back.entry == vote.entry);
  }

  restart.Promise({}, {disk.promised + 1, disk.accepted});
  assert(log.Reopen().suffix.promised == disk.promised + 1);
}

struct Damaged final : Journal {
  Contents saved;

  std::optional<Contents> Load() override { return saved; }
  void Save(Update) override { throw std::logic_error("Recovery wrote to disk"); }
};

void Damage() {
  const Group group(Options{"g", 0, {1, 1, 1}});
  Damaged store;
  journal::Log log(group, store);
  auto reject = [&] { Reject<std::runtime_error>([&] { (void)log.Reopen(); }); };

  store.saved = {{2, 2, 0}, EncodeGeneration(group, "", 1, {}, {}), {}};
  reject();
  store.saved.cursor = {1, 2, 96};
  reject();
  store.saved.segment = journal::EncodePromise(group, {1, 2}, 1);
  assert(log.Reopen().suffix.promised == 1);
  store.saved.cursor = {1, 1, 0};
  reject();

  store.saved = {{UINT64_MAX, UINT64_MAX, 0}, EncodeGeneration(group, "", UINT64_MAX, {}, {}), {}};
  assert(log.Reopen().number == UINT64_MAX);
  Reject<std::overflow_error>([&] { log.Promise({}, {1, {}}); });
  Reject<std::overflow_error>([&] { log.Install({}, {}); });
}

void Sizes() {
  const Group full(Options{"fees", 1, {3, 2, 2}});
  const Group compact(Options{"fees", 1, {3, 2, 2}, "till/1"});
  const Group named(FamilyOptions{"fees", 1, 3, {3, 5, 6}, {3, 5, 6}, "till/1"});

  for (auto live : {Slot{0}, Slot{8}, kMaxSlots - 1}) {
    Growth(full, live, {}, 99);
    Growth(compact, live, {8, ""}, 105);
    Growth(compact, live, {1024, std::string(kMaxStateBytes, 't')}, 105);
    Growth(named, live, {1024, "Alice"}, 148);
  }
}

}  // namespace
}  // namespace quorumkit::paxos

int main() {
  quorumkit::paxos::Sizes();
  quorumkit::paxos::Rotate(false);
  quorumkit::paxos::Rotate(true);
  quorumkit::paxos::Damage();
}
