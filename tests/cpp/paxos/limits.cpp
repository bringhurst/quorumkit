#include <cassert>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

#include "../../simulation/paxos/reader.hpp"
#include "notebook.hpp"
#include "quorumkit/paxos/driver.hpp"

namespace quorumkit::paxos {
namespace {

// B's only vote is at slot 65,536. Will C run out of room trying to
// take over? Build that disk directly. Keep these byte counts independent
// of the driver's record reader. PaxosDisk2 uses network byte order.
void Number(std::string& out, uint64_t n, unsigned width = 8) {
  while (width != 0) {
    out.push_back(static_cast<char>(n >> (8 * --width)));
  }
}

std::string Image(Ballot promise, uint32_t count, const std::string& votes) {
  std::string out;
  Number(out, 10, 4);
  out += "PaxosDisk2";
  Number(out, 4, 4);
  out += "file";
  Number(out, 3);
  Number(out, 2);
  Number(out, 2);
  Number(out, 1);
  Number(out, 0, 4);  // A full log has no checkpoint format.
  Number(out, 1);     // Base sequence.
  Number(out, promise);
  Number(out, 0);
  Number(out, 0, 4);
  Number(out, count, 4);
  out += votes;

  Number(out, out.size(), 4);
  Number(out, test::Reader::Checksum(out));
  return out;
}

std::string Command(Slot slot, const std::string& bytes) {
  std::string out;
  Number(out, slot);
  Number(out, 1);
  out.push_back(1);
  Number(out, bytes.size(), 4);
  return out + bytes;
}

const Options kB{"file", 1, {3, 2, 2}};
const Options kC{"file", 2, {3, 2, 2}};

using test::Notebook;
using test::Reject;
using test::To;

void SparseTakeover() {
  const std::string name(kMaxCommandBytes, 's');
  Notebook second, third;
  second.Seed(1, Image(1, 1, Command(kMaxSlots, name)));
  auto b = Driver::Reopen(kB, second);
  {
    auto c = Driver::Create(kC, third);
    const auto promise = b.Receive(2, To(c.Prepare(), 1));
    auto step = c.Receive(1, To(promise, 2));
    assert(step.more);
    const auto full = third.image;
    Reject<LogFull>([&] { (void)c.Submit("one too many"); });
    Reject<LogFull>([&] { (void)c.BeginReadBarrier(); });
    assert(third.image == full);

    size_t sent = 0;
    for (;;) {
      assert(!step.outgoing.empty() && step.outgoing.size() <= 2 * kSendWindow);
      for (const auto& packet : step.outgoing) {
        if (packet.to != 1) {
          continue;
        }

        ++sent;
        // Command follows the accept header. A no-op has no length or value.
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
    assert(third.image == full);

    // A higher ballot cancels the pass. No old slot can slip out on Retry.
    assert(!c.Receive(1, To(b.Prepare(), 2)).outgoing.empty());
    assert(c.Retry().outgoing.empty());
  }

  // C's new disk has a vote in every slot, including the holes.
  auto back = Driver::Reopen(kC, third);
  assert(back.GetStatus().promised == 5);
  assert(back.Prepare().outgoing.size() == 2);
}

void CheckLengths() {
  const std::string vote = Command(2, "");
  const auto valid = Image(1, 1, vote);
  auto bad = [](std::string_view bytes) {
    Notebook broken;
    broken.Seed(1, std::string(bytes));
    Reject<std::runtime_error>([&] { (void)Driver::Reopen(kB, broken); });
    assert(broken.image->base == bytes);
  };

  for (size_t n = 0; n < valid.size(); ++n) {
    bad(std::string_view(valid).substr(0, n));
  }
  bad(valid + "x");
  bad(Image(0, 1, vote));
  bad(Image(1, UINT32_MAX, vote));
  bad(Image(1, 2, vote + vote));
  bad(Image(1, 1, Command(0, "")));
  bad(Image(1, 1, Command(kMaxSlots + 1, "")));
  bad(Image(1, 1, Command(1, std::string(kMaxCommandBytes + 1, 'x'))));

  // A marker needs a positive origin no higher than the saved vote.
  auto marker = vote.substr(0, 16);
  marker.push_back(2);
  bad(Image(1, 1, marker));
  Number(marker, 0);
  bad(Image(1, 1, marker));
  marker.back() = 2;
  bad(Image(1, 1, marker));

  // A packet can fit the promise limit and still contain a bad command.
  Notebook first, disk;
  auto b = Driver::Create(kB, disk);
  auto a = Driver::Create({"file", 0, {3, 2, 2}}, first);
  const auto promise = b.Receive(0, To(a.Prepare(), 1));
  (void)a.Receive(1, To(promise, 0));
  auto invalid = To(a.Submit(""), 1);
  invalid.resize(invalid.size() - 4);
  Number(invalid, kMaxCommandBytes + 1, 4);
  invalid.append(kMaxCommandBytes + 1, 'x');
  const auto preserved = disk.image;
  assert(b.Receive(0, invalid).outgoing.empty());
  assert(disk.image == preserved);

  Notebook local;
  Reject<std::invalid_argument>(
      [&] { (void)Driver::Create({std::string(kMaxGroupBytes + 1, 'g'), 0, {1, 1, 1}}, local); });
  auto one = Driver::Create({std::string(kMaxGroupBytes, 'g'), 0, {1, 1, 1}}, local);
  (void)one.Prepare();
  const auto before = local.image;
  Reject<std::invalid_argument>([&] { (void)one.Submit(std::string(kMaxCommandBytes + 1, 'x')); });
  assert(local.image == before);
  assert(one.Submit(std::string(kMaxCommandBytes, 'x')).submitted == 1);
  assert(one.Submit("").submitted == 2);
}

void LastBallot() {
  // 2^64 - 1 belongs to C. B owns the number immediately before it.
  Notebook disk;
  disk.Seed(1, Image(UINT64_MAX - 2, 0, ""));
  auto b = Driver::Reopen(kB, disk);
  assert(!b.Prepare().outgoing.empty());
  assert(b.GetStatus().ballot == UINT64_MAX - 1);
  const auto saved = disk.image;
  Reject<BallotsExhausted>([&] { (void)b.Retry(); });
  assert(saved == disk.image);

  Notebook last;
  auto c = Driver::Create(kC, last);
  const auto response = b.Receive(2, To(c.Prepare(), 1));
  (void)c.Receive(1, To(response, 2));
  const auto prepare = c.Prepare();
  assert(c.GetStatus().ballot == UINT64_MAX);
  Reject<BallotsExhausted>([&] { (void)c.Prepare(); });
  assert(c.GetStatus().promised == UINT64_MAX);

  // Neither peer can start another ballot. Finish the last one.
  const auto promise = b.Receive(2, To(prepare, 1));
  (void)c.Receive(1, To(promise, 2));
  const auto vote = b.Receive(2, To(c.Submit("Steve"), 1));
  const auto receipt = c.Receive(1, To(vote, 2));
  assert(receipt.ready.size() == 1 && receipt.ready.front().command == "Steve");
}

void LastPeer() {
  // A single promise is enough to start. Every one of the 64 votes
  // must arrive before the caller sees a receipt.
  Notebook disk;
  const quorumkit_paxos_configuration quorum{64, 1, 64};
  auto leader = Driver::Create({"file", 0, quorum}, disk);
  assert(leader.Prepare().outgoing.size() == 63);
  const auto proposal = leader.Submit("Steve");
  for (Peer peer = 1; peer < 64; ++peer) {
    Notebook other;
    auto voter = Driver::Create({"file", peer, quorum}, other);
    const auto reply = voter.Receive(0, To(proposal, peer));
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
