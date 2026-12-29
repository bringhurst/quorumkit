#pragma once

#include <cstdint>
#include <optional>
#include <random>
#include <string>

#include "journal.hpp"

namespace quorumkit::paxos::test {

// If we add a disk write to the driver, should the next client suddenly
// pick a different desk? Give the workload, network and disks separate
// streams. Only the recorder constructs them. A replay reads each draw,
// including the choice to leave the power on during a save.
class Workload {
 public:
  Workload(Journal& journal, uint64_t seed) : journal_(journal) {
    const uint64_t network = seed ^ 0x6e6574;
    const uint64_t disk = seed ^ 0x6469736b;
    journal_.Expect("streams workload=" + std::to_string(seed) + " network=" + std::to_string(network) +
                    " disk=" + std::to_string(disk));
    if (journal_.Recording()) {
      workload_.emplace(seed);
      network_.emplace(network);
      disk_.emplace(disk);
    }
  }

  bool Tick() {
    if (journal_.Recording()) {
      if (tick_ == 350) {
        return false;
      }
      journal_.Expect("tick " + std::to_string(++tick_));
    } else {
      if (!journal_.Next("tick ")) {
        return false;
      }
      const auto next = journal_.TakeNumber("tick ");
      if (next <= tick_ || next > 350) {
        throw Mismatch("Invalid workload tick " + std::to_string(next));
      }
      tick_ = next;
    }
    return true;
  }

  uint64_t Target(uint64_t peers) { return Pick("peer", peers, workload_); }
  uint64_t Action() { return Pick("action", 16, workload_); }
  uint64_t Delay() { return 1 + Pick("delay", 12, network_); }
  bool Duplicate() { return Pick("copy", 5, network_) == 0; }
  bool Lose() { return Pick("loss", 6, network_) == 0; }
  uint64_t Cut() { return Pick("cut", 16, disk_); }

  std::string Command() {
    if (!journal_.Recording()) {
      return journal_.TakeBytes("order ");
    }

    // Give each request distinct bytes. The replay stores them under the order tag.
    auto command = "file-" + std::to_string(++requests_);
    journal_.Expect("order " + Hex(command));
    return command;
  }

 private:
  using Stream = std::optional<std::mt19937_64>;

  uint64_t Pick(const std::string& name, uint64_t choices, Stream& stream) {
    const auto prefix = name + " ";
    if (stream) {
      const auto draw = (*stream)() % choices;
      journal_.Expect(prefix + std::to_string(draw));
      return draw;
    }

    const auto draw = journal_.TakeNumber(prefix);
    if (draw >= choices) {
      throw Mismatch("Invalid " + name + " at tick " + std::to_string(tick_));
    }
    return draw;
  }

  Journal& journal_;
  Stream workload_;
  Stream network_;
  Stream disk_;
  uint64_t tick_ = 0;
  uint64_t requests_ = 0;
};

}  // namespace quorumkit::paxos::test
