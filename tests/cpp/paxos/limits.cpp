#include <cassert>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

#include "quorumkit/paxos/driver.hpp"

namespace quorumkit::paxos {
namespace {

// B's only vote is at slot 65,536. Will C run out of room trying to
// take over? Build that disk directly. Keep these byte counts independent
// of the driver's record reader. PaxosDisk1 uses network byte order.
void Number(std::string& out, uint64_t n, unsigned width = 8) {
  while (width != 0) {
    out.push_back(static_cast<char>(n >> (8 * --width)));
  }
}

std::string Image(Ballot promise, uint32_t count, const std::string& votes) {
  std::string out;
  Number(out, 10, 4);
  out += "PaxosDisk1";
  Number(out, 4, 4);
  out += "moon";
  Number(out, 3);
  Number(out, 2);
  Number(out, 2);
  Number(out, 1);
  Number(out, promise);
  Number(out, count, 4);
  return out + votes;
}

std::string Order(Slot slot, const std::string& bytes) {
  std::string out;
  Number(out, slot);
  Number(out, 1);
  out.push_back(1);
  Number(out, bytes.size(), 4);
  return out + bytes;
}

const Options kB{"moon", 1, {3, 2, 2}};
const Options kC{"moon", 2, {3, 2, 2}};

Driver::Save Save(std::string& disk) {
  return [&](std::string image) { disk = std::move(image); };
}

const std::string& To(const Step& step, Peer peer) {
  for (const auto& packet : step.outgoing) {
    if (packet.to == peer) {
      return packet.bytes;
    }
  }
  throw std::logic_error("Missing packet");
}

template <class Failure, class Action>
void Reject(Action action) {
  try {
    action();
    assert(false);
  } catch (const Failure&) {
  }
}

void SparseTakeover() {
  const std::string name(kMaxCommandBytes, 's');
  std::string second = Image(1, 1, Order(kMaxSlots, name));
  std::string third;
  Driver b(kB, Save(second), second);
  Driver c(kC, Save(third));
  const auto promise = b.Receive(2, To(c.Prepare(), 1));
  auto step = c.Receive(1, To(promise, 2));
  assert(step.more);
  const auto full = third;
  Reject<std::length_error>([&] { (void)c.Submit("one too many"); });
  assert(third == full);

  size_t sent = 0;
  for (;;) {
    assert(!step.outgoing.empty() && step.outgoing.size() <= 2 * kSendWindow);
    for (const auto& packet : step.outgoing) {
      if (packet.to != 1) {
        continue;
      }

      ++sent;
      // Order follows the accept header. A no-op has no length or value.
      const auto& body = packet.bytes;
      uint64_t slot = 0;
      for (size_t i = 59; i < 67; ++i) {
        slot = 256 * slot + static_cast<unsigned char>(body.at(i));
      }
      assert(slot == sent);
      if (sent < kMaxSlots) {
        assert(body.size() == 68 && body.back() == 0);
      } else {
        assert(body.size() == 72 + name.size() && body.ends_with(name));
      }
    }

    if (!step.more) {
      break;
    }
    step = c.Retry();
  }
  assert(sent == kMaxSlots);
  assert(c.Retry().outgoing.front().bytes.size() == 68);
  assert(third == full);

  // A higher ballot cancels the pass. No old slot can slip out on Retry.
  assert(!c.Receive(1, To(b.Prepare(), 2)).outgoing.empty());
  assert(c.Retry().outgoing.empty());

  // C's new disk has a vote in every slot, including the holes.
  Driver back(kC, Save(third), third);
  assert(back.GetStatus().promised == 5);
  assert(back.Prepare().outgoing.size() == 2);
}

void CheckLengths() {
  const std::string vote = Order(2, "");
  const auto valid = Image(1, 1, vote);
  std::string disk;
  auto bad = [&](std::string_view bytes) {
    Reject<std::runtime_error>([&] { Driver broken(kB, Save(disk), bytes); });
    assert(disk.empty());
  };

  for (size_t n = 0; n < valid.size(); ++n) {
    bad(std::string_view(valid).substr(0, n));
  }
  bad(valid + "x");
  bad(Image(0, 1, vote));
  bad(Image(1, UINT32_MAX, vote));
  bad(Image(1, 2, vote + vote));
  bad(Image(1, 1, Order(0, "")));
  bad(Image(1, 1, Order(kMaxSlots + 1, "")));
  bad(Image(1, 1, Order(1, std::string(kMaxCommandBytes + 1, 'x'))));

  // A packet can fit the promise limit and still contain a bad order.
  Driver b(kB, Save(disk));
  std::string first;
  Driver a({"moon", 0, {3, 2, 2}}, Save(first));
  const auto promise = b.Receive(0, To(a.Prepare(), 1));
  (void)a.Receive(1, To(promise, 0));
  auto invalid = To(a.Submit(""), 1);
  invalid.resize(invalid.size() - 4);
  Number(invalid, kMaxCommandBytes + 1, 4);
  invalid.append(kMaxCommandBytes + 1, 'x');
  const auto preserved = disk;
  assert(b.Receive(0, invalid).outgoing.empty());
  assert(disk == preserved);

  std::string local;
  const auto save = Save(local);
  Reject<std::invalid_argument>([&] { Driver wrong({std::string(kMaxGroupBytes + 1, 'g'), 0, {1, 1, 1}}, save); });
  Driver one({std::string(kMaxGroupBytes, 'g'), 0, {1, 1, 1}}, save);
  (void)one.Prepare();
  const auto before = local;
  Reject<std::invalid_argument>([&] { (void)one.Submit(std::string(kMaxCommandBytes + 1, 'x')); });
  assert(local == before);
  assert(one.Submit(std::string(kMaxCommandBytes, 'x')).submitted == 1);
  assert(one.Submit("").submitted == 2);
}

void LastBallot() {
  // 2^64 - 1 belongs to C. B owns the number immediately before it.
  std::string image = Image(UINT64_MAX - 2, 0, "");
  Driver b(kB, Save(image), image);
  assert(!b.Prepare().outgoing.empty());
  assert(b.GetStatus().ballot == UINT64_MAX - 1);
  const auto saved = image;
  Reject<std::overflow_error>([&] { (void)b.Retry(); });
  assert(saved == image);

  std::string last;
  Driver c(kC, Save(last));
  const auto response = b.Receive(2, To(c.Prepare(), 1));
  (void)c.Receive(1, To(response, 2));
  assert(!c.Prepare().outgoing.empty());
  assert(c.GetStatus().ballot == UINT64_MAX);
  Reject<std::overflow_error>([&] { (void)c.Prepare(); });
}

void LastPeer() {
  // A single promise is enough to start. Every one of the 64 votes
  // must arrive before the customer sees a receipt.
  std::string disk;
  const quorumkit_paxos_configuration quorum{64, 1, 64};
  Driver leader({"shop", 0, quorum}, Save(disk));
  assert(leader.Prepare().outgoing.size() == 63);
  const auto order = leader.Submit("Steve");
  for (Peer peer = 1; peer < 64; ++peer) {
    std::string other;
    Driver voter({"shop", peer, quorum}, Save(other));
    const auto reply = voter.Receive(0, To(order, peer));
    assert(leader.Receive(peer, To(reply, 0)).ready.size() == (peer == 63 ? 1 : 0));
    assert(leader.Receive(peer, To(reply, 0)).ready.empty());
  }
}

}  // namespace
}  // namespace quorumkit::paxos

int main() {
  quorumkit::paxos::SparseTakeover();
  quorumkit::paxos::CheckLengths();
  quorumkit::paxos::LastBallot();
  quorumkit::paxos::LastPeer();
}
