#include "records.hpp"

#include <cassert>
#include <numeric>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

#include "../notebook.hpp"

namespace quorumkit::paxos::ring {
namespace {

// Does B's disk still say ABC after a restart? First damage one byte.
// Then give B a valid checksum on a record it could never have saved.
using Notebook = test::DrawingStore;
using test::Reject;

const Group kA{"book", 0, 5};
const Group kB{"book", 1, 5};
const Group kC{"book", 2, 5};
const Route kRoute{1, {0, 1, 2, 3, 4}};
const Vote kSteve{1, std::string("Steve\0", 6)};

void Images() {
  Notebook disk;
  Reject<std::runtime_error>([&] { (void)Unicast::Reopen(kB, disk); });
  const auto image = EncodeImage(kB, {kRoute, kSteve});
  for (size_t i = 0; i < image.size(); ++i) {
    disk.image = image.substr(0, i);
    Reject<std::runtime_error>([&] { (void)Unicast::Reopen(kB, disk); });
    disk.image = image;
    disk.image->at(i) ^= 1;
    Reject<std::runtime_error>([&] { (void)Unicast::Reopen(kB, disk); });
  }

  for (const auto& invalid : {Disk{{}, kSteve}, Disk{{1, {}}, {}}, Disk{{1, {0, 1, 1}}, {}},
                              Disk{{1, {0, 2, 3, 1}}, {}}, Disk{kRoute, {2, "Gale"}}}) {
    disk.image = EncodeImage(kB, invalid);
    Reject<std::runtime_error>([&] { (void)Unicast::Reopen(kB, disk); });
  }

  disk.image = image;
  Reject<std::logic_error>([&] { (void)Unicast::Create(kB, disk); });
  Reject<std::runtime_error>([&] { (void)Unicast::Reopen(kA, disk); });
  Reject<std::runtime_error>([&] { (void)Unicast::Reopen({"card", 1, 5}, disk); });
  Reject<std::runtime_error>([&] { (void)Unicast::Reopen({"book", 1, 4}, disk); });
  const auto b = Unicast::Reopen(kB, disk);
  Reject<std::logic_error>([&] { (void)Unicast::Reopen(kB, disk); });
  static_assert(!std::is_convertible_v<Store&, Journal&>);
  assert(b.GetStatus().pinned == kRoute && b.GetStatus().accepted == 1);
}

void Packets() {
  Notebook disk;
  MemoryJournal direct;
  disk.image = EncodeImage(kB, {kRoute, kSteve});
  auto b = Unicast::Reopen(kB, disk);
  auto other = Driver::Create({"book", 1, {5, 3, 3}}, direct);
  const auto before = disk.image;
  const auto packet = EncodeMessage(kA, {Kind::kVote, kRoute, kSteve, {0}});
  assert(other.Receive(0, packet).outgoing.empty());
  MemoryJournal leader;
  auto owner = Driver::Create({"book", 0, {5, 3, 3}}, leader);
  assert(b.Receive(0, test::To(owner.Prepare(), 1)).outgoing.empty());

  auto drop = [&](const std::string& bytes) {
    const auto step = b.Receive(0, bytes);
    assert(step.outgoing.empty() && step.ready.empty() && step.passed.empty());
    assert(disk.image == before);
  };
  for (size_t i = 0; i < packet.size(); ++i) {
    drop(packet.substr(0, i));
    auto damage = packet;
    damage[i] ^= 1;
    drop(damage);
  }
  drop(packet + "x");
  drop(std::string(2049, 's'));
  drop(EncodeMessage({"card", 0, 5}, {Kind::kVote, kRoute, kSteve, {0}}));
  drop(EncodeMessage(kC, {Kind::kVote, kRoute, kSteve, {0}}));
  drop(EncodeMessage(kA, {Kind::kVote, kRoute, {1, "Steve"}, {0}}));
  drop(EncodeMessage(kA, {Kind::kVote, kRoute, {6, "Steve"}, {0}}));
  drop(EncodeMessage(kA, {Kind::kVote, kRoute, kSteve, {0, 0}}));
  drop(EncodeMessage(kA, {Kind::kVote, {1, {0, 1, 4}}, kSteve, {0}}));
  drop(EncodeMessage(kA, {Kind::kDecision, kRoute, kSteve, {0, 1}}));
  drop(EncodeMessage(kA, {Kind::kPromise, kRoute, {}}));
  drop(EncodeMessage(kA, {static_cast<Kind>(255), kRoute}));

  const auto next = b.Receive(0, packet);
  assert(next.outgoing.size() == 1 && next.outgoing.front().to == 2);
  const auto vote = DecodeMessage(kC, 1, next.outgoing.front().bytes).value();
  assert(vote.vote.command == kSteve.command);
}

void Limits() {
  Notebook disk;
  Reject<std::invalid_argument>([&] { (void)Unicast::Create({"", 0, 5}, disk); });
  Reject<std::invalid_argument>([&] { (void)Unicast::Create({"book", 0, 65}, disk); });
  Reject<std::invalid_argument>([&] { (void)Unicast::Create({"book", 5, 5}, disk); });
  auto a = Unicast::Create(kA, disk);
  for (const auto& path : {Path{}, Path{0, 1}, Path{1, 0, 2}, Path{0, 1, 5}, Path{0, 1, 2, 1}}) {
    Reject<std::invalid_argument>([&] { (void)a.Propose(path, "Gale"); });
  }
  Reject<std::invalid_argument>([&] { (void)a.Propose(kRoute.path, std::string(kMaxCommandBytes + 1, 'a')); });
  assert(a.GetStatus().pinned.ballot == 0);

  const Group last{std::string(kMaxGroupBytes, 'm'), 63, 64};
  Path path(64);
  std::iota(path.rbegin(), path.rend(), 0);
  const Route route{64, path};
  const Vote vote{64, std::string(kMaxCommandBytes, 'x')};
  Notebook full;
  full.image = EncodeImage(last, {route, vote});
  auto owner = Unicast::Reopen(last, full);
  const auto step = owner.Retry();
  assert(step.passed == Path{63} && step.outgoing.at(0).to == 62);
  const Group second{last.name, 62, 64};
  assert(DecodeMessage(second, 63, step.outgoing.front().bytes).value().vote.command == vote.command);

  Notebook spent;
  spent.image = EncodeImage({"book", 0, 1}, {{UINT64_MAX, {0}}, {}});
  auto alone = Unicast::Reopen({"book", 0, 1}, spent);
  Reject<BallotsExhausted>([&] { (void)alone.Propose({0}, "Gale"); });
  assert(alone.GetStatus().pinned.ballot == UINT64_MAX);
}

// B has spent its last number. E can still put B on the voting path.
void LastRoute() {
  const Route previous{UINT64_MAX - 3, {1, 2, 3}};
  Notebook disk;
  disk.image = EncodeImage(kB, {previous, {}});
  auto b = Unicast::Reopen(kB, disk);
  Reject<BallotsExhausted>([&] { (void)b.Propose({1, 3, 4}, "Gale"); });
  assert(b.GetStatus().pinned == previous);

  const Group e{"book", 4, 5};
  const Route last{UINT64_MAX, {4, 1, 0}};
  const auto promise = b.Receive(4, EncodeMessage(e, {Kind::kPrepare, last}));
  assert(b.GetStatus().pinned == last);
  assert(DecodeMessage(e, 1, test::To(promise, 4)).value().kind == Kind::kPromise);
}

}  // namespace
}  // namespace quorumkit::paxos::ring

int main() {
  quorumkit::paxos::ring::Images();
  quorumkit::paxos::ring::Packets();
  quorumkit::paxos::ring::Limits();
  quorumkit::paxos::ring::LastRoute();
}
