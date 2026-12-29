#include <array>
#include <cassert>
#include <deque>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "../../cpp/paxos/notebook.hpp"
#include "oracle.hpp"

namespace quorumkit::paxos::test {
namespace {

// E has been offline since the first request. B can send the till
// through slot two. Will E give Alice the same receipt if it only runs
// the later requests? Run the same schedule with a full log and a compact
// one. Compare every choice and receipt. See Paxos Made Live, §5.5.
struct Receipt {
  std::string request;
  Slot first;

  bool operator==(const Receipt&) const = default;
};

struct Till {
  Slot applied = 0;
  std::map<std::string, Receipt> receipts;
  unsigned refused = 0;

  bool operator==(const Till&) const = default;

  std::string Encode() const {
    std::ostringstream out;
    out << applied << ' ' << refused << ' ' << receipts.size();
    for (const auto& [id, receipt] : receipts) {
      out << ' ' << std::quoted(id) << ' ' << std::quoted(receipt.request) << ' ' << receipt.first;
    }
    return out.str();
  }

  static Till Restore(const Checkpoint& copy) {
    std::istringstream in(copy.state);
    Till till;
    size_t count;
    Check((in >> till.applied >> till.refused >> count) && till.applied == copy.cut, "Wrong till position");
    for (size_t i = 0; i < count; ++i) {
      std::string id, request;
      Slot first;
      Check((in >> std::quoted(id) >> std::quoted(request) >> first) && first <= copy.cut, "Missing receipt");
      Check(till.receipts.emplace(id, Receipt{request, first}).second, "Duplicate receipt");
    }
    Check(in.eof(), "Trailing data in till");
    return till;
  }

  void Apply(Slot slot, const std::optional<std::string>& command) {
    Check(slot == applied + 1, "Skipped or repeated a till slot");
    applied = slot;
    if (!command) {
      return;
    }

    const auto id = command->substr(0, command->find(':'));
    const auto [saved, fresh] = receipts.try_emplace(id, *command, slot);
    if (!fresh && saved->second.request != *command) {
      ++refused;
    }
  }
};

// Replay starts above the greatest cut in the frozen quorum.
struct Image {
  std::string group;
  std::string format;
  Till checkpoint;
  Disk disk;
};

struct Replay {
  Till checkpoint;
  std::map<Slot, Value> suffix;
};

std::optional<Replay> Recover(const std::vector<Image>& promises) {
  const auto& local = promises.at(0);
  std::map<Slot, Till> copies;
  for (const auto& row : promises) {
    if (row.group != local.group || row.format != local.format || row.disk.promised != local.disk.promised) {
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
    for (const auto& [slot, vote] : row.disk.accepted) {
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

struct Result {
  Till till;
  std::vector<Value> chosen;

  bool operator==(const Result&) const = default;
};

enum class Log { kFull, kCompact };

class Offices {
 public:
  Offices(quorumkit_paxos_configuration quorum, Log log) : quorum_(quorum), log_(log) {
    for (Peer peer = 0; peer < quorum_.size; ++peer) {
      auto& door = doors_[peer];
      door.disk.publish = [this, peer](Journal::Update update) {
        auto& store = doors_[peer].disk;
        store.Commit(std::move(update));
        oracle_.Saved(Group(peer), *store.image);
        CheckTill(peer, *store.image);
      };
      door.driver.emplace(Driver::Create(Group(peer), door.disk));
    }
  }

  Result Run() {
    // B's checkpoint includes a read. C's earlier copy ends at the fee.
    Drain(0, doors_[0].driver->Prepare());
    doors_[4].driver.reset();
    File("Alice/1:Steve");
    Save(2);
    Mark(0);
    Save(1);
    assert(doors_[2].checkpoint.applied == 1 && doors_[1].checkpoint.applied == 2);

    // Only A sees slot three. With five promises, E must ask A too.
    File("Carol/1:Gale", true);
    // The same number earns the original receipt only if the spelling matches.
    File("Alice/1:Steve");
    File("Alice/1:Shirley");
    File("Bob/1:");
    Mark(0);
    assert(doors_[4].till.applied == 0);

    for (Peer peer = 0; peer < quorum_.size; ++peer) {
      auto& door = doors_[peer];
      door.driver.reset();
      door.till = {};
      door.driver.emplace(Driver::Reopen(Group(peer), door.disk));
      if (auto copy = door.driver->GetCheckpoint()) {
        door.till = Till::Restore(*copy);
      }
      if (log_ == Log::kCompact) {
        assert(door.till == door.checkpoint);
      }
    }

    TakeOver();
    RejectWrongCopy();
    Compare();

    // E can now drop every vote. Its next marker still belongs in slot nine.
    Save(4);
    Mark(4);
    assert(doors_[4].till.applied == 9 && delivered_.back().barrier.value().slot == 9);

    Result result{doors_[4].till, {}};
    for (Slot slot = 1; slot <= result.till.applied; ++slot) {
      result.chosen.push_back(oracle_.Choice(slot));
    }
    return result;
  }

 private:
  struct Door {
    Notebook disk;
    std::optional<Driver> driver;
    Till till;
    Till checkpoint;
  };

  Options Group(Peer peer) const {
    Options group{"fees", peer, quorum_};
    if (log_ == Log::kCompact) {
      group.checkpoint_format = "till/1";
    }
    return group;
  }

  void Save(Peer peer) {
    auto& door = doors_[peer];
    door.checkpoint = door.till;
    if (log_ == Log::kCompact) {
      door.driver->SaveCheckpoint({door.till.applied, door.till.Encode()});
    }
  }

  // Compute the expected receipt table from saved votes alone. Even a
  // restart before the next delivery must recover the right bytes.
  void CheckTill(Peer peer, const Journal::Contents& image) const {
    const auto disk = Reference::Recover(Group(peer), image);
    if (disk.copy.cut == 0) {
      return;
    }

    Till expected;
    for (Slot slot = 1; slot <= disk.copy.cut; ++slot) {
      expected.Apply(slot, oracle_.Choice(slot).command);
    }
    Check(Till::Restore({disk.copy.cut, disk.state}) == expected, "Checkpoint changed a receipt");
  }

  void File(const std::string& command, bool lose = false) {
    oracle_.Offered(command);
    Drain(0, doors_[0].driver->Submit(command), lose);
  }

  void Mark(Peer peer) {
    const auto expected = oracle_.Read(Group(peer));
    auto mark = doors_[peer].driver->BeginReadBarrier();
    assert(mark.started_read == expected);
    Drain(peer, std::move(mark));
  }

  void Drain(Peer from, Step first, bool lose = false) {
    std::deque<std::pair<Peer, Step>> steps;
    steps.emplace_back(from, std::move(first));
    while (!steps.empty()) {
      auto [sender, step] = std::move(steps.front());
      steps.pop_front();
      assert(!step.more);

      auto& till = doors_[sender].till;
      if (step.restored) {
        assert(step.restored->cut > till.applied);
        till = Till::Restore(*step.restored);
      }
      for (const auto& decision : step.ready) {
        oracle_.Delivered("fees", decision, till.applied);
        till.Apply(decision.slot, decision.command);
        if (sender == 4) {
          delivered_.push_back(decision);
        }
      }

      for (const auto& packet : step.outgoing) {
        oracle_.Sent(Group(sender), packet);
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
    for (const auto& packet : prepare.outgoing) {
      oracle_.Sent(Group(4), packet);
    }

    promises_.push_back({"fees", "till/1", e.checkpoint, Reference::Recover(Group(4), *e.disk.image)});

    for (Peer peer : {1, 2, 3, 0}) {
      auto& voter = doors_[peer];
      const auto reply = voter.driver->Receive(4, To(prepare, peer));
      assert(reply.outgoing.size() == 1);
      oracle_.Sent(Group(peer), reply.outgoing.front());

      const auto& bytes = To(reply, 4);
      const auto report = oracle_.Received(Group(4), peer, bytes).value();
      promises_.push_back({"fees", "till/1", voter.checkpoint, report.disk});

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
    mixed[1].group = "file";
    assert(!Recover(mixed));

    mixed = promises_;
    mixed[1].format = "till/2";
    assert(!Recover(mixed));

    mixed = promises_;
    --mixed[1].disk.promised;
    assert(!Recover(mixed));

    mixed = promises_;
    mixed[2].checkpoint = mixed[1].checkpoint;
    assert(Recover(mixed));
    mixed[2].checkpoint.receipts.clear();
    assert(!Recover(mixed));
  }

  void Compare() {
    const auto replay = Recover(promises_).value();
    const auto disk = Reference::Recover(Group(4), *doors_[4].disk.image);
    auto till = replay.checkpoint;
    const Slot cut = log_ == Log::kCompact ? 2 : 0;
    assert(disk.copy.cut == cut && delivered_.size() == 7 - cut);
    assert(till.applied == 2 && replay.suffix.size() == 5);
    assert(disk.promised == 5 && disk.accepted.size() == delivered_.size());
    for (const auto& [slot, value] : replay.suffix) {
      assert(disk.accepted.at(slot).ballot == disk.promised);
      assert(disk.accepted.at(slot).value == value);

      const auto& decision = delivered_.at(slot - cut - 1);
      assert(decision.slot == slot && decision.command == value.command);
      assert((decision.barrier ? decision.barrier->ballot : 0) == value.origin);
      till.Apply(slot, value.command);
    }

    assert(till == doors_[4].till);
    assert(till.receipts.at("Alice/1").first == 1 && till.refused == 1);
    assert(till.receipts.at("Bob/1").first == 6);
    assert(till.receipts.contains("Carol/1") == (quorum_.prepare_count == 5));

    std::cout << (log_ == Log::kCompact ? "compact " : "full ") << quorum_.prepare_count << '/' << quorum_.accept_count
              << " cut=" << disk.copy.cut << " replay=" << delivered_.size() << " receipts=" << till.receipts.size()
              << '\n';

    oracle_.Offered("Alice/2:Glen");
    auto nextFee = doors_[4].driver->Submit("Alice/2:Glen");
    assert(nextFee.submitted == till.applied + 1);
    Drain(4, std::move(nextFee));
    assert(doors_[4].till.receipts.at("Alice/2").first == 8);
  }

  const quorumkit_paxos_configuration quorum_;
  const Log log_;
  std::array<Door, 5> doors_;
  Oracle oracle_;
  std::vector<Image> promises_;
  std::vector<Decision> delivered_;
};

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  using quorumkit::paxos::test::Log;
  using quorumkit::paxos::test::Offices;

  for (auto group : {quorumkit_paxos_configuration{5, 3, 3}, {5, 4, 2}, {5, 5, 1}}) {
    const auto full = Offices(group, Log::kFull).Run();
    const auto compact = Offices(group, Log::kCompact).Run();
    assert(full == compact);
  }
}
