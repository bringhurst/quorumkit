#include <array>
#include <cassert>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../cpp/paxos/notebook.hpp"
#include "reference.hpp"

namespace quorumkit::paxos::test {
namespace {

// C misses three windows of requests. It asks A for a checkpoint and A
// crashes. Can C recover from B and still give Alice her first receipt?
// Keep every request and every reply in the test. Give each desk room
// for just eight slots between checkpoints. See Paxos Made Live, §5.5.
constexpr Peer kA = 0, kB = 1, kC = 2, kD = 3;
constexpr Slot kBatch = 8;

// Alice numbers her tickets from one with no gaps. Odd tickets cost one
// dollar and even tickets cost two. Receipt n shows the balance after
// ticket n. How many numbers does the desk need to save?
struct Till {
  Slot applied = 0;
  Slot issued = 0;

  Slot Apply(const Decision& entry) {
    assert(entry.slot == applied + 1);
    applied = entry.slot;
    const auto number = std::stoull(entry.command.value());
    assert(number > 0 && number <= issued + 1);
    if (number == issued + 1) {
      ++issued;
    }
    return Receipt(number);
  }

  Slot Receipt(Slot number) const {
    assert(number > 0 && number <= issued);
    return number + number / 2;
  }

  Checkpoint Save() const { return {applied, std::to_string(issued)}; }
};

struct Door {
  Notebook disk;
  std::optional<Driver> peer;
  Till till;
};

class Offices {
 public:
  explicit Offices(quorumkit_paxos_configuration quorum) : quorum_(quorum) {
    for (Peer id = 0; id < doors_.size(); ++id) {
      doors_[id].peer.emplace(Driver::Create(Group(id), doors_[id].disk));
    }
  }

  void Run(Slot count) {
    assert(Prepare(kA).outgoing.empty());
    doors_[kC].peer.reset();
    for (Slot slot = 1; slot <= count; ++slot) {
      File(slot);
      if (slot % kBatch == 0) {
        Save(kA);
        Save(kB);
        Save(kD);
      }
    }
    const Slot cut = count - count % kBatch;
    assert(At(kA).GetStatus().cut == cut && At(kB).GetStatus().cut == cut);

    Restart(kC);
    assert(doors_[kC].till.applied == 0);
    const auto fetch = Prepare(kC);
    const auto delayed = At(kA).Receive(kC, To(fetch, kA));
    Restart(kA);
    assert(At(kA).Receive(kC, To(At(kC).Retry(), kA)).outgoing.empty());
    Reject<std::logic_error>([&] { (void)At(kC).Submit("1"); });

    // B still has its whole till. Close one more slot before every
    // disk restarts. The next quorum will send C to B.
    At(kB).SaveCheckpoint({cut + 1, std::to_string(issued_.at(cut))});
    for (Peer id = 0; id < doors_.size(); ++id) {
      Restart(id);
    }
    const auto retry = Prepare(kC);
    assert(!At(kC).Receive(kA, To(delayed, kC)).restored);
    const auto page = At(kB).Receive(kC, To(retry, kB));
    const auto recovery = At(kC).Receive(kB, To(page, kC));
    assert(recovery.restored.value().cut == cut + 1);
    Restore(kC, *recovery.restored);
    Recover(recovery, count - cut - 1);

    const auto& back = doors_[kC].till;
    assert(back.applied == count && back.issued == receipts_.size());
    for (Slot number = 1; number <= receipts_.size(); ++number) {
      assert(back.Receipt(number) == receipts_[number - 1]);
    }

    commands_.push_back("1");
    replies_.push_back(receipts_.front());
    const auto next = At(kC).Submit("1");
    assert(next.submitted == count + 1);
    Recover(next, 1);
    assert(back.applied == count + 1 && back.issued == receipts_.size());
    std::cout << quorum_.prepare_count << '/' << quorum_.accept_count << " cut=" << recovery.restored->cut
              << " receipts=" << back.issued << " next=" << next.submitted << '\n';
  }

 private:
  Options Group(Peer peer) const { return {"fees", peer, quorum_, "tickets/1"}; }
  Driver& At(Peer id) { return doors_[id].peer.value(); }

  void Save(Peer id) {
    const auto copy = doors_[id].till.Save();
    At(id).SaveCheckpoint(copy);

    const auto disk = Reference::Recover(Group(id), *doors_[id].disk.image);
    assert(disk.copy.cut == copy.cut && disk.accepted.empty());
    assert(disk.state == std::to_string(issued_.at(copy.cut - 1)));
  }

  void Restore(Peer id, const Checkpoint& copy) {
    auto& till = doors_[id].till;
    till = {copy.cut, std::stoull(copy.state)};
    assert(till.issued == issued_.at(copy.cut - 1));
  }

  void Restart(Peer id) {
    auto& door = doors_[id];
    door.peer.reset();
    door.till = {};
    door.peer.emplace(Driver::Reopen(Group(id), door.disk));
    if (const auto copy = At(id).GetCheckpoint()) {
      Restore(id, *copy);
    }
  }

  Step Prepare(Peer owner) {
    const auto prepare = At(owner).Prepare();
    for (const auto& packet : prepare.outgoing) {
      const auto promise = At(packet.to).Receive(owner, packet.bytes);
      auto result = At(owner).Receive(packet.to, To(promise, owner));
      if (!result.outgoing.empty() || At(owner).GetStatus().phase == Phase::kLeader) {
        return result;
      }
    }
    throw std::logic_error("Missing promise");
  }

  void Apply(Peer id, const Step& step) {
    for (const auto& entry : step.ready) {
      assert(entry.command == commands_.at(entry.slot - 1));
      const auto reply = doors_[id].till.Apply(entry);
      assert(reply == replies_.at(entry.slot - 1));
    }
  }

  void CheckVote(Peer id, Slot slot, Ballot ballot) const {
    const auto disk = Reference::Recover(Group(id), *doors_[id].disk.image);
    const auto& vote = disk.accepted.at(slot);
    assert(vote.ballot == ballot && vote.value.command == commands_.at(slot - 1));
  }

  void File(Slot slot) {
    // Keep the full receipt table here. Retry Alice's first request every
    // 17 slots. The retry must leave the money in the drawer alone.
    const bool repeat = slot % 17 == 0;
    if (!repeat) {
      const auto before = receipts_.empty() ? 0 : receipts_.back();
      const auto price = receipts_.size() % 2 == 0 ? 1 : 2;
      receipts_.push_back(before + price);
    }
    commands_.push_back(repeat ? "1" : std::to_string(receipts_.size()));
    replies_.push_back(repeat ? receipts_.front() : receipts_.back());
    issued_.push_back(receipts_.size());

    auto step = At(kA).Submit(commands_.back());
    assert(step.submitted == slot);
    const auto ballot = At(kA).GetStatus().ballot;
    CheckVote(kA, slot, ballot);

    // A counts its own vote. Only the 3/3 group needs D as well as B.
    for (Peer peer : {kB, kD}) {
      if (!step.ready.empty()) {
        break;
      }
      const auto vote = At(peer).Receive(kA, To(step, peer));
      CheckVote(peer, slot, ballot);
      auto decision = At(kA).Receive(peer, To(vote, kA));
      if (!decision.ready.empty()) {
        step = std::move(decision);
      }
    }

    assert(step.ready.size() == 1);
    Apply(kA, step);
    for (Peer peer : {kB, kD}) {
      // With one vote A emits the accept and the decision together.
      const auto learned = At(peer).Receive(kA, To(step, peer, quorum_.accept_count == 1 ? 1 : 0));
      assert(learned.ready.size() == 1);
      Apply(peer, learned);
    }
  }

  void Recover(const Step& step, Slot slots) {
    const auto first = doors_[kC].till.applied + 1;
    const auto ballot = At(kC).GetStatus().ballot;
    for (Slot i = 0; i < slots; ++i) {
      CheckVote(kC, first + i, ballot);
    }
    Apply(kC, step);

    for (Slot i = 0; i < slots && quorum_.accept_count > 1; ++i) {
      for (Peer peer : {kB, kD}) {
        const auto vote = At(peer).Receive(kC, To(step, peer, i));
        CheckVote(peer, first + i, ballot);
        const auto choice = At(kC).Receive(peer, To(vote, kC));
        Apply(kC, choice);
        if (!choice.ready.empty()) {
          break;
        }
      }
    }
  }

  quorumkit_paxos_configuration quorum_;
  std::array<Door, 5> doors_;
  std::vector<std::string> commands_;
  std::vector<Slot> replies_, issued_, receipts_;
};

}  // namespace
}  // namespace quorumkit::paxos::test

int main(int argc, char** argv) {
  assert(argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--long"));
  const auto count = argc == 1 ? 197 : 3 * 65536 + 5;
  for (unsigned prepare : {3, 4, 5}) {
    quorumkit::paxos::test::Offices({5, prepare, 6 - prepare}).Run(count);
  }
}
