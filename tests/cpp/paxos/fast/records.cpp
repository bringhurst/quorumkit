#include "records.hpp"

#include <cassert>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <type_traits>

#include "../notebook.hpp"

namespace quorumkit::paxos::fast {
namespace {

// What if A asks for all five fast votes after reopening the drawing?
// Check the whole policy on both disks and packets. A valid
// checksum cannot tell us which desks saved the vote.
using Notebook = test::DrawingStore;
using test::Reject;

const Group kA{"book", 0, {5, 3, 3, 4}};
const Group kB{"book", 1, {5, 3, 3, 4}};
const Group kOther{"book", 0, {5, 3, 3, 5}};
const Vote kSteve{1, std::string("Steve\0", 6)};

void Images() {
  Notebook disk;
  Reject<std::runtime_error>([&] { (void)Drawing::Reopen(kA, disk); });
  const Disk saved{2, kSteve};
  const auto image = EncodeImage(kA, saved);
  assert(DecodeImage(kA, image) == saved);
  for (size_t i = 0; i < image.size(); ++i) {
    disk.image = image.substr(0, i);
    Reject<std::runtime_error>([&] { (void)Drawing::Reopen(kA, disk); });
    disk.image = image;
    disk.image->at(i) ^= 1;
    Reject<std::runtime_error>([&] { (void)Drawing::Reopen(kA, disk); });
  }

  disk.image = EncodeImage(kA, {0, kSteve});
  Reject<std::runtime_error>([&] { (void)Drawing::Reopen(kA, disk); });
  disk.image = EncodeImage(kA, {1, {1, std::string(kMaxCommandBytes + 1, 's')}});
  Reject<std::runtime_error>([&] { (void)Drawing::Reopen(kA, disk); });
  disk.image = image;
  Reject<std::logic_error>([&] { (void)Drawing::Create(kA, disk); });
  Reject<std::runtime_error>([&] { (void)Drawing::Reopen(kOther, disk); });
  Reject<std::runtime_error>([&] { (void)Drawing::Reopen(kB, disk); });
  Reject<std::runtime_error>([&] { (void)Drawing::Reopen({"card", 0, kA.quorum}, disk); });
  test::Notebook foreign;
  foreign.Seed(1, *disk.image);
  Reject<std::runtime_error>([&] { (void)Driver::Reopen({"book", 0, {5, 3, 3}}, foreign); });

  const auto a = Drawing::Reopen(kA, disk);
  Reject<std::logic_error>([&] { (void)Drawing::Reopen(kA, disk); });
  static_assert(!std::is_convertible_v<Store&, Journal&>);
  const auto status = a.GetStatus();
  assert(status.accepted == 1 && status.promised == 2 && status.open == 0 && status.preparing == 0);
}

void Packets() {
  Notebook disk;
  MemoryJournal direct;
  auto b = Drawing::Create(kB, disk);
  auto owner = Driver::Create({"book", 0, {5, 3, 3}}, direct);
  assert(b.Receive(0, test::To(owner.Prepare(), 1)).outgoing.empty());

  const auto before = disk.image;
  const Message message{Kind::kAccept, 1, kSteve};
  const auto packet = EncodeMessage(kA, message);
  auto drop = [&](const std::string& bytes) {
    assert(!DecodeMessage(kB, 0, bytes));
    const auto step = b.Receive(0, bytes);
    assert(step.outgoing.empty() && step.ready.empty());
    assert(disk.image == before && b.GetStatus().open == 0);
  };
  for (size_t i = 0; i < packet.size(); ++i) {
    drop(packet.substr(0, i));
    auto damage = packet;
    damage[i] ^= 1;
    drop(damage);
  }

  drop(packet + "x");
  drop(std::string(kMaxRecordBytes + 1, 'x'));
  drop(EncodeMessage(kOther, message));
  drop(EncodeMessage(kB, message));
  drop(EncodeMessage({"card", 0, kA.quorum}, message));
  drop(EncodeMessage(kA, {Kind::kAccept, 3, {3, "Shirley"}}));
  drop(EncodeMessage(kA, {Kind::kOpen, 2}));
  drop(EncodeMessage(kA, {Kind::kPrepare, 0}));
  drop(EncodeMessage(kA, {Kind::kPrepare, 3}));
  drop(EncodeMessage(kA, {Kind::kPromise, 1}));
  drop(EncodeMessage(kA, {Kind::kPromise, 3, {3, "Steve"}}));
  drop(EncodeMessage(kA, {Kind::kPreempted, 3, {}, 3}));
  drop(EncodeMessage(kA, {Kind::kVoted, 1, {1, std::string(kMaxCommandBytes + 1, 's')}}));
  drop(EncodeMessage(kA, {static_cast<Kind>(255), 1}));

  assert(b.Receive(2, packet).outgoing.empty());
  assert(b.Receive(UINT64_MAX, packet).outgoing.empty());
  assert(b.Receive(1, packet).outgoing.empty());
  assert(DecodeMessage(kB, 0, packet).value() == message);
  const auto reply = b.Receive(0, packet);
  assert(reply.outgoing.size() == 4 && b.GetStatus().accepted == 1);
  assert(DecodeMessage(kA, 1, test::To(reply, 0)).value().vote == kSteve);
  assert(owner.Receive(1, test::To(reply, 0)).outgoing.empty());
}

void Limits() {
  Notebook disk;
  Reject<std::invalid_argument>([&] { (void)Drawing::Create({"", 0, kA.quorum}, disk); });
  Reject<std::invalid_argument>([&] { (void)Drawing::Create({"book", 5, kA.quorum}, disk); });
  Reject<std::invalid_argument>([&] { (void)Drawing::Create({"book", 0, {5, 3, 3, 3}}, disk); });
  Reject<std::invalid_argument>([&] { (void)Drawing::Create({std::string(256, 'a'), 0, kA.quorum}, disk); });
  auto a = Drawing::Create(kA, disk);
  const std::string tooBig(kMaxCommandBytes + 1, 's');
  Reject<std::invalid_argument>([&] { (void)a.Recover(tooBig); });
  Reject<std::invalid_argument>([&] { (void)a.Propose(1, tooBig); });
  assert(a.GetStatus().promised == 0);

  const Group last{std::string(kMaxGroupBytes, 'x'), 63, {64, 64, 1, 33}};
  const Group first{last.name, 0, last.quorum};
  const Vote longVote{UINT64_MAX - 1, std::string(kMaxCommandBytes, 's')};
  const Message promise{Kind::kPromise, UINT64_MAX, longVote};
  const auto bytes = EncodeMessage(first, promise);
  assert(bytes.size() <= kMaxRecordBytes && DecodeMessage(last, 0, bytes).value() == promise);

  Notebook full;
  full.image = EncodeImage(last, {UINT64_MAX - 1, longVote});
  assert(full.image->size() <= kMaxRecordBytes);
  auto peer = Drawing::Reopen(last, full);
  const auto prepare = peer.OpenFast();
  assert(prepare.outgoing.size() == 63);
  assert(peer.GetStatus().promised == UINT64_MAX);
  const auto saved = full.image;
  Reject<BallotsExhausted>([&] { (void)peer.Recover("Glen"); });
  Reject<BallotsExhausted>([&] { (void)peer.Retry(); });
  assert(peer.GetStatus().accepted == longVote.round && full.image == saved);

  // Peer zero has no rounds left. It can still promise the last one to peer 63.
  Notebook other;
  other.image = EncodeImage(first, {UINT64_MAX - 1, longVote});
  auto voter = Drawing::Reopen(first, other);
  Reject<BallotsExhausted>([&] { (void)voter.OpenFast(); });
  const auto reply = voter.Receive(63, test::To(prepare, 0));
  assert(test::To(reply, 63) == bytes);
}

}  // namespace
}  // namespace quorumkit::paxos::fast

int main() {
  quorumkit::paxos::fast::Images();
  quorumkit::paxos::fast::Packets();
  quorumkit::paxos::fast::Limits();
}
