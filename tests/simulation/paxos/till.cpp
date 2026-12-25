#include <array>
#include <cassert>
#include <deque>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../../cpp/paxos/notebook.hpp"
#include "oracle.hpp"

namespace quorumkit::paxos::test {
namespace {

// E has been offline since the first drawing. B can send the till
// through slot two. Will E give Ada the same receipt if it only runs
// the later orders? Keep every vote so the real driver can answer the
// same question by starting at slot one. See Paxos Made Live, §5.5.
struct Receipt {
  std::string order;
  Slot first;

  bool operator==(const Receipt&) const = default;
};

struct Till {
  Slot applied = 0;
  std::map<std::string, Receipt> receipts;
  unsigned refused = 0;

  bool operator==(const Till&) const = default;

  void Apply(Slot slot, const std::optional<std::string>& command) {
    Check(slot == applied + 1, "Skipped or repeated a till slot");
    applied = slot;
    if (!command) {
      return;
    }

    const auto id = command->substr(0, command->find(':'));
    const auto [saved, fresh] = receipts.try_emplace(id, *command, slot);
    if (!fresh && saved->second.order != *command) {
      ++refused;
    }
  }
};

// Keep the full votes behind each promise. Replay starts above the
// greatest cut in the frozen quorum.
struct Image {
  std::string group;
  std::string format;
  Till checkpoint;
  Disk full;
};

struct Replay {
  Till checkpoint;
  std::map<Slot, Value> suffix;
};

std::optional<Replay> Recover(const std::vector<Image>& promises) {
  const auto& local = promises.at(0);
  std::map<Slot, Till> copies;
  for (const auto& row : promises) {
    if (row.group != local.group || row.format != local.format || row.full.promised != local.full.promised) {
      return std::nullopt;
    }

    const auto [copy, fresh] = copies.emplace(row.checkpoint.applied, row.checkpoint);
    if (!fresh && copy->second != row.checkpoint) {
      return std::nullopt;
    }
  }

  Replay replay{copies.rbegin()->second, {}};
  const Slot cut = replay.checkpoint.applied;
  Votes latest;
  for (const auto& row : promises) {
    for (const auto& [slot, vote] : row.full.accepted) {
      if (slot > cut && (!latest.contains(slot) || latest.at(slot).ballot < vote.ballot)) {
        latest.insert_or_assign(slot, vote);
      }
    }
  }

  if (!latest.empty()) {
    const Slot last = latest.rbegin()->first;
    for (Slot slot = cut + 1; slot <= last; ++slot) {
      replay.suffix.emplace(slot, latest.contains(slot) ? latest.at(slot).value : Value{});
    }
  }
  return replay;
}

class Shop {
 public:
  explicit Shop(quorumkit_paxos_configuration quorum) : quorum_(quorum) {
    for (Peer peer = 0; peer < quorum_.size; ++peer) {
      auto& door = doors_[peer];
      door.disk.publish = [this, peer](std::string image) {
        oracle_.Saved(Group(peer), image);
        doors_[peer].disk.image = std::move(image);
      };
      door.driver.emplace(Driver::Create(Group(peer), door.disk));
    }
  }

  void Run() {
    // B's checkpoint includes a read. C's earlier copy ends at the sale.
    Drain(0, doors_[0].driver->Prepare());
    doors_[4].driver.reset();
    Order("Ada/1:Steve");
    doors_[2].checkpoint = doors_[2].till;
    Mark();
    doors_[1].checkpoint = doors_[1].till;
    assert(doors_[2].checkpoint.applied == 1 && doors_[1].checkpoint.applied == 2);

    // Only A sees slot three. With five promises, E must ask A too.
    Order("Charlie/1:Moon", true);
    Order("Ada/1:Steve");
    Order("Ada/1:Shirley");
    Order("Bo/1:");
    Mark();
    assert(doors_[4].till.applied == 0);

    for (Peer peer = 0; peer < quorum_.size; ++peer) {
      auto& door = doors_[peer];
      door.driver.reset();
      door.till = {};
      door.driver.emplace(Driver::Reopen(Group(peer), door.disk));
    }

    TakeOver();
    RejectWrongCopy();
    Compare();
  }

 private:
  struct Door {
    Notebook disk;
    std::optional<Driver> driver;
    Till till;
    Till checkpoint;
  };

  Options Group(Peer peer) const { return {"moon", peer, quorum_}; }

  void Order(const std::string& command, bool lose = false) {
    oracle_.Offered(command);
    Drain(0, doors_[0].driver->Submit(command), lose);
  }

  void Mark() {
    const auto expected = oracle_.Read(Group(0));
    auto mark = doors_[0].driver->BeginReadBarrier();
    assert(mark.started_read == expected);
    Drain(0, std::move(mark));
  }

  void Drain(Peer from, Step first, bool lose = false) {
    std::deque<std::pair<Peer, Step>> steps;
    steps.emplace_back(from, std::move(first));
    while (!steps.empty()) {
      auto [sender, step] = std::move(steps.front());
      steps.pop_front();
      assert(!step.more);

      auto& till = doors_[sender].till;
      for (const auto& decision : step.ready) {
        oracle_.Delivered("moon", decision, till.applied);
        till.Apply(decision.slot, decision.command);
        if (sender == 4) {
          delivered_.push_back(decision);
        }
      }

      for (const auto& packet : step.outgoing) {
        if (lose || !doors_[packet.to].driver) {
          continue;
        }
        oracle_.Received(Group(packet.to), sender, packet.bytes);
        steps.emplace_back(packet.to, doors_[packet.to].driver->Receive(sender, packet.bytes));
      }
    }
  }

  void TakeOver() {
    auto& e = doors_[4];
    const auto prepare = e.driver->Prepare();
    promises_.push_back({"moon", "till/1", e.checkpoint, Reference::Image(Group(4), *e.disk.image)});

    for (Peer peer : {1, 2, 3, 0}) {
      auto& voter = doors_[peer];
      const auto reply = voter.driver->Receive(4, To(prepare, peer));
      const auto& bytes = To(reply, 4);
      oracle_.Received(Group(4), peer, bytes);
      promises_.push_back({"moon", "till/1", voter.checkpoint, Reference::Promise(Group(4), peer, bytes).value()});

      auto step = e.driver->Receive(peer, bytes);
      if (promises_.size() == quorum_.prepare_count) {
        Drain(4, std::move(step));
        return;
      }
      assert(step.ready.empty() && step.outgoing.empty());
    }
  }

  void RejectWrongCopy() const {
    auto mixed = promises_;
    mixed[1].group = "sun";
    assert(!Recover(mixed));

    mixed = promises_;
    mixed[1].format = "till/2";
    assert(!Recover(mixed));

    mixed = promises_;
    --mixed[1].full.promised;
    assert(!Recover(mixed));

    mixed = promises_;
    mixed[2].checkpoint = mixed[1].checkpoint;
    assert(Recover(mixed));
    mixed[2].checkpoint.receipts.clear();
    assert(!Recover(mixed));
  }

  void Compare() {
    const auto replay = Recover(promises_).value();
    const auto disk = Reference::Image(Group(4), *doors_[4].disk.image);
    auto till = replay.checkpoint;
    assert(till.applied == 2 && delivered_.size() == 7 && replay.suffix.size() == 5);
    assert(disk.promised == 5 && disk.accepted.size() == delivered_.size());
    for (const auto& [slot, value] : replay.suffix) {
      assert(disk.accepted.at(slot).ballot == disk.promised);
      assert(disk.accepted.at(slot).value == value);

      const auto& full = delivered_.at(slot - 1);
      assert(full.slot == slot && full.command == value.command);
      assert((full.barrier ? full.barrier->ballot : 0) == value.origin);
      till.Apply(slot, value.command);
    }

    assert(till == doors_[4].till);
    assert(till.receipts.at("Ada/1").first == 1 && till.refused == 1);
    assert(till.receipts.at("Bo/1").first == 6);
    assert(till.receipts.contains("Charlie/1") == (quorum_.prepare_count == 5));

    oracle_.Offered("Eve/1:Mars");
    auto sale = doors_[4].driver->Submit("Eve/1:Mars");
    assert(sale.submitted == till.applied + 1);
    Drain(4, std::move(sale));
    assert(doors_[4].till.receipts.at("Eve/1").first == 8);

    std::cout << quorum_.prepare_count << '/' << quorum_.accept_count << " cut=" << replay.checkpoint.applied
              << " replay=" << replay.suffix.size() << " receipts=" << till.receipts.size() << '\n';
  }

  const quorumkit_paxos_configuration quorum_;
  std::array<Door, 5> doors_;
  Oracle oracle_;
  std::vector<Image> promises_;
  std::vector<Decision> delivered_;
};

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  for (auto group : {quorumkit_paxos_configuration{5, 3, 3}, {5, 4, 2}, {5, 5, 1}}) {
    quorumkit::paxos::test::Shop(group).Run();
  }
}
