// Bob lost his reply for 7. Hold that checkpoint while A saves 9.
// Reopen on the old journal and read the worker's first copy offline.
#include <cassert>
#include <future>
#include <string>
#include <utility>

#include "notebook.hpp"

namespace quorumkit::paxos::test {
namespace {

constexpr auto kInstance = "district-2026";
const Options kBook{"fees", 0, {1, 1, 1}, "fees/1"};
const std::string kFirst{41, 7, 7};
const std::string kNext{41, 7, 7, 42, 2, 9};

// Independent Adler-32 values for this 100-byte record. A valid checksum
// cannot make a zero cut or a wrong state length legal.
void CheckFields(const std::string& record) {
  assert(record.size() == 100 && record.substr(0, 5) == "QKPC\x01");
  const auto rewrite = [&](size_t offset, char value, uint32_t checksum) {
    auto bytes = record;
    bytes.at(offset) = value;
    for (size_t i = 0; i < 4; ++i) bytes.at(bytes.size() - 1 - i) = static_cast<char>(checksum >> (8 * i));
    return bytes;
  };
  assert(rewrite(76, 1, 0x67e709ac) == record);
  for (const auto& invalid : {rewrite(76, 0, 0x67d709ab), rewrite(84, 0, 0x67df09ab), rewrite(84, 2, 0x67ef09ad),
                              rewrite(88, 4, 0x67eb09ad), rewrite(88, 2, 0x67e309ab)}) {
    Reject<std::invalid_argument>([&] { (void)CheckpointCopy::Read(kBook, kInstance, invalid); });
  }
}

void TwoFees() {
  Notebook disk;
  std::optional<CheckpointCopy> first;
  std::optional<CheckpointCopy> second;
  {
    auto voter = Driver::Create(kBook, disk);
    (void)voter.Prepare();
    assert(!voter.PinCheckpoint());
    assert(voter.Submit(std::string{41, 7}).ready.at(0).slot == 1);
    voter.SaveCheckpoint({1, kFirst});
    const auto old = disk.image;
    first = voter.PinCheckpoint(1);
    assert(first && first->Cut() == 1 && first->State() == kFirst);
    assert(!voter.PinCheckpoint(2) && disk.image == old);
    Reject<std::invalid_argument>([&] { (void)voter.PinCheckpoint(kLastSlot + 1); });

    assert(voter.Submit(std::string{42, 2}).ready.at(0).slot == 2);
    assert(voter.PinCheckpoint()->Cut() == 1);
    voter.SaveCheckpoint({2, kNext});
    second = voter.PinCheckpoint(2);
    assert(second && second->State() == kNext);
    // A later promise and a read ticket never enter the export.
    (void)voter.Prepare();
    const auto barrier = voter.BeginReadBarrier();
    assert(barrier.started_read && barrier.started_read->slot == 3);
    assert(voter.PinCheckpoint()->Encode(kInstance, 1) == second->Encode(kInstance, 1));
  }

  const auto saved = disk.image;
  auto worker = std::async(std::launch::async, [copy = std::move(*first)] { return copy.Encode(kInstance, 1); });
  Reject<std::logic_error>([&] { (void)first->Cut(); });
  const auto record = worker.get();
  CheckFields(record);
  const auto earlier = CheckpointCopy::Read(kBook, kInstance, record);
  assert(earlier.cut == 1 && earlier.results_from == 1 && earlier.state == kFirst);
  Reject<std::invalid_argument>([&] { (void)second->Encode(kInstance, 0); });
  Reject<std::invalid_argument>([&] { (void)second->Encode(kInstance, 3); });
  Reject<std::invalid_argument>([&] { (void)second->Encode("", 1); });
  const auto later = CheckpointCopy::Read(kBook, kInstance, second->Encode(kInstance, 2));
  assert(later.cut == 2 && later.results_from == 2 && later.state == kNext);
  assert(disk.image == saved);

  // Only the complete journal can reopen this voter.
  auto back = Driver::Reopen(kBook, disk);
  assert(back.GetStatus().promised == 2 && back.GetStatus().cut == 2);
  assert(back.PinCheckpoint()->Encode(kInstance, 1) == second->Encode(kInstance, 1));

  Notebook wrong;
  wrong.Seed(1, record);
  Reject<std::runtime_error>([&] { (void)Driver::Reopen(kBook, wrong); });

  for (size_t i = 0; i < record.size(); ++i) {
    Reject<std::invalid_argument>([&] { (void)CheckpointCopy::Read(kBook, kInstance, record.substr(0, i)); });
    auto damaged = record;
    damaged[i] ^= 1;
    Reject<std::invalid_argument>([&] { (void)CheckpointCopy::Read(kBook, kInstance, damaged); });
  }
  Reject<std::invalid_argument>([&] { (void)CheckpointCopy::Read(kBook, kInstance, record + "x"); });
  Reject<std::invalid_argument>([&] { (void)CheckpointCopy::Read(kBook, "district-2027", record); });
  auto changed = kBook;
  changed.checkpoint_format = "fees/2";
  Reject<std::invalid_argument>([&] { (void)CheckpointCopy::Read(changed, kInstance, record); });
}

void FixedPolicy() {
  const FamilyOptions group{"fees", 0, 3, {3, 5, 6}, {3, 5, 6}, "fees/1"};
  auto other = group;
  other.peer = 1;
  Notebook left, right;
  auto a = Driver::Create(group, left);
  auto b = Driver::Create(other, right);
  const auto prepare = a.Prepare();
  (void)a.Receive(1, To(b.Receive(0, To(prepare, 1)), 0));
  const auto accept = a.Submit(std::string{41, 7});
  auto done = a.Receive(1, To(b.Receive(0, To(accept, 1)), 0));
  assert(done.ready.at(0).slot == 1);
  (void)b.Receive(0, To(done, 1));
  a.SaveCheckpoint({1, kFirst});
  b.SaveCheckpoint({1, kFirst});

  const auto record = a.PinCheckpoint()->Encode(kInstance, 1);
  assert(b.PinCheckpoint()->Encode(kInstance, 1) == record);
  assert(CheckpointCopy::Read(other, kInstance, record).state == kFirst);
  other.accepts = {3, 5};
  Reject<std::invalid_argument>([&] { (void)CheckpointCopy::Read(other, kInstance, record); });
  const Options counts{"fees", 0, {3, 2, 2}, "fees/1"};
  Reject<std::invalid_argument>([&] { (void)CheckpointCopy::Read(counts, kInstance, record); });
}

void Limits() {
  MemoryJournal full;
  auto longLog = Driver::Create(Options{"fees", 0, {1, 1, 1}}, full);
  Reject<std::logic_error>([&] { (void)longLog.PinCheckpoint(); });

  MemoryJournal disk;
  auto voter = Driver::Create(kBook, disk);
  (void)voter.Prepare();
  for (const size_t size : {size_t{0}, kMaxStateBytes}) {
    const auto slot = voter.Submit("").submitted;
    voter.SaveCheckpoint({slot, std::string(size, '\0')});
    const auto record = voter.PinCheckpoint()->Encode(kInstance, 1);
    const auto checked = CheckpointCopy::Read(kBook, kInstance, record);
    assert(checked.cut == slot && checked.state == std::string(size, '\0'));
  }
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::test::TwoFees();
  quorumkit::paxos::test::FixedPolicy();
  quorumkit::paxos::test::Limits();
}
