#include <cassert>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "batch.hpp"
#include "notebook.hpp"
#include "records.hpp"

namespace quorumkit::paxos::test {
namespace {

// The store reports an error while saving Alice's receipt. Did the
// replacement reach disk? Restart on either side of publication. Steve's
// marker in slot two must survive both crashes with its original ballot.
const Options kOne{"fees", 0, {1, 1, 1}, "till/1"};
const Options kFull{"fees", 0, kOne.quorum};

void PowerCut(bool renamed) {
  Notebook disk;
  const std::string receipt("Alice\0", 6);
  const ReadBarrier ticket{"fees", 2, 1};
  {
    auto desk = Driver::Create(kOne, disk);
    assert(!desk.GetCheckpoint());
    (void)desk.Prepare();
    assert(desk.Submit("Alice").ready.at(0).slot == 1);
    assert(desk.BeginReadBarrier().started_read == ticket);
    assert(desk.Submit("").ready.at(0).slot == 3);

    disk.publish = [&](Journal::Update replacement) {
      Reject<Stopped>([&] { (void)desk.GetCheckpoint(); });
      assert(replacement.StartsBase());

      const auto& saved = *disk.image;
      auto base = RecoverGeneration(kOne, "till/1", saved.base);
      const auto before = journal::Replay(kOne, std::move(base), saved.cursor.sequence, saved.segment);
      const auto after = RecoverGeneration(kOne, "till/1", replacement.data);
      assert(before.number == 5 && after.number == 6);
      assert(before.suffix.accepted.size() == 3 && after.suffix.accepted.size() == 2);
      assert(after.checkpoint.cut == 1 && after.checkpoint.state == receipt);
      assert(after.suffix.promised == 1 && after.suffix.accepted.begin()->first == 2);
      if (renamed) {
        disk.Commit(std::move(replacement));
      }
      throw std::runtime_error("power cut");
    };
    Reject<std::runtime_error>([&] { desk.SaveCheckpoint({1, receipt}); });
    Reject<Stopped>([&] { (void)desk.Retry(); });
    disk.publish = {};
  }

  auto back = Driver::Reopen(kOne, disk);
  assert(back.GetStatus().promised == 1 && back.GetStatus().cut == (renamed ? 1 : 0));
  assert(back.GetCheckpoint().has_value() == renamed);
  if (renamed) {
    assert(back.GetCheckpoint()->state == receipt);
  }

  const auto step = back.Prepare();
  assert(back.GetStatus().ballot == 2 && !step.restored);
  assert(step.ready.size() == (renamed ? 2 : 3));
  if (!renamed) {
    assert(step.ready.front().command == "Alice");
  }
  assert(step.ready.at(step.ready.size() - 2).barrier == ticket);
  assert(step.ready.back().command == "");
  back.SaveCheckpoint({3, "complete"});
  assert(back.Submit("Bob").submitted == 4);
}

void Bootstrap() {
  Notebook disk;
  for (const auto& format : {std::string(), std::string(kMaxFormatBytes + 1, 'f')}) {
    Reject<std::invalid_argument>([&] { (void)Driver::Create({"fees", 0, kOne.quorum, format}, disk); });
    assert(!disk.image);
  }

  {
    auto desk = Driver::Create(kOne, disk);
    (void)desk.Prepare();
    (void)desk.Submit("Alice");
    desk.SaveCheckpoint({1, ""});
    (void)desk.Submit("Bob");
    const auto image = disk.image;
    Reject<std::invalid_argument>([&] { desk.SaveCheckpoint({1, ""}); });
    Reject<std::invalid_argument>([&] { desk.SaveCheckpoint({0, ""}); });
    Reject<std::invalid_argument>([&] { desk.SaveCheckpoint({3, ""}); });
    Reject<std::invalid_argument>([&] { desk.SaveCheckpoint({2, std::string(kMaxStateBytes + 1, 'x')}); });
    assert(disk.image == image && desk.GetStatus().cut == 1);
  }

  Reject<std::runtime_error>([&] { (void)Driver::Reopen(kFull, disk); });
  Reject<std::runtime_error>([&] { (void)Driver::Reopen({"fees", 0, kOne.quorum, "till/2"}, disk); });
  disk.image->base.back() ^= 1;
  Reject<std::runtime_error>([&] { (void)Driver::Reopen(kOne, disk); });

  Notebook old;
  {
    auto desk = Driver::Create(kFull, old);
    (void)desk.Prepare();
    (void)desk.Submit("Alice");
    Reject<std::invalid_argument>([&] { desk.SaveCheckpoint({1, "Alice"}); });
  }
  Reject<std::runtime_error>([&] { (void)Driver::Reopen(kOne, old); });
}

// Did B's vote reach disk before the power failed? A repeats the same
// accept after restart. Count the saves required to release the reply.
void LostReply(bool renamed, bool compact) {
  const Options a{"fees", 0, {3, 2, 2}, compact ? kOne.checkpoint_format : std::nullopt};
  const Options b{"fees", 1, a.quorum, a.checkpoint_format};
  const auto format = a.checkpoint_format.value_or("");
  Notebook first, second;
  auto desk = Driver::Create(a, first);
  Step proposal;
  {
    auto voter = Driver::Create(b, second);
    const auto reply = voter.Receive(0, To(desk.Prepare(), 1));
    (void)desk.Receive(1, To(reply, 0));
    proposal = desk.Submit("Steve");

    second.publish = [&](Journal::Update update) {
      assert(!update.StartsBase());
      if (renamed) {
        second.Commit(std::move(update));
      }
      throw std::runtime_error("power cut");
    };
    Reject<std::runtime_error>([&] { (void)voter.Receive(0, To(proposal, 1)); });
    Reject<Stopped>([&] { (void)voter.Receive(0, To(proposal, 1)); });
  }

  size_t saves = 0;
  second.publish = [&](Journal::Update update) {
    assert(!update.StartsBase());
    ++saves;
    second.Commit(std::move(update));
  };
  auto back = Driver::Reopen(b, second);
  const auto reply = back.Receive(0, To(proposal, 1));
  const auto copy = back.Receive(0, To(proposal, 1));
  assert(To(reply, 0) == To(copy, 0));
  assert(saves == (renamed ? 0 : 1));
  assert(desk.Receive(1, To(copy, 0)).ready.at(0).command == "Steve");

  // Neither a new value nor a marker can reuse the ballot in this slot.
  for (const Entry& entry : {Entry{"Shirley"}, Entry{Marker{1}}}) {
    const auto conflict = EncodeMessage(a, {Kind::kAccept, 1, 1, entry}, format);
    assert(back.Receive(0, conflict).outgoing.empty());
  }
  assert(saves == (renamed ? 0 : 1));

  // A higher promise blocks the old accept. Voting for the same name
  // at the higher ballot takes a new save.
  saves = 0;
  const auto report = back.Receive(0, To(desk.Prepare(), 1));
  const auto later = desk.Receive(1, To(report, 0));
  const auto reject = back.Receive(0, To(proposal, 1));
  assert(To(reject, 0) == EncodeMessage(b, {Kind::kPreempted, 4}, format));
  assert(saves == 1);

  const auto fresh = back.Receive(0, To(later, 1));
  assert(To(fresh, 0) == EncodeMessage(b, {Kind::kAccepted, 4, 1}, format));
  assert(saves == 2);
}

void LastGeneration() {
  Notebook disk;
  disk.Seed(UINT64_MAX - 1, EncodeGeneration(kOne, "till/1", UINT64_MAX - 1, {1, "Alice"}, {1, {}}));
  auto desk = Driver::Reopen(kOne, disk);
  (void)desk.Prepare();
  const auto last = disk.image;
  Reject<std::overflow_error>([&] { (void)desk.Submit("Bob"); });
  Reject<Stopped>([&] { (void)desk.GetStatus(); });
  assert(last == disk.image);
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::test::PowerCut(false);
  quorumkit::paxos::test::PowerCut(true);
  quorumkit::paxos::test::Bootstrap();
  quorumkit::paxos::test::LastGeneration();
  for (bool compact : {false, true}) {
    quorumkit::paxos::test::LostReply(false, compact);
    quorumkit::paxos::test::LostReply(true, compact);
  }
}
