#pragma once

#include <map>
#include <set>
#include <stdexcept>
#include <utility>

#include "records.hpp"

namespace quorumkit::paxos::test {

// What if the leader dies before a single acknowledgment arrives? Look at
// the disks. Keep every vote ever saved, including the ones a later ballot
// overwrote. Count voters independently of the driver's bit mask.
inline void Check(bool condition, const char* problem) {
  if (!condition) {
    throw std::runtime_error(problem);
  }
}

class Oracle {
 public:
  void Offered(const std::string& command) { offered_.insert(command); }

  void Saved(const Options& options, std::string_view image) {
    auto next = Recover(options, image);
    auto& old = disks_[options.peer];
    Check(old.promised <= next.promised, "Promise moved backwards");
    for (const auto& [slot, vote] : old.accepted) {
      Check(next.accepted.contains(slot), "Disk forgot a slot");
      Check(vote.ballot <= next.accepted.at(slot).ballot, "Vote moved backwards");
    }

    for (const auto& [slot, vote] : next.accepted) {
      Check(!vote.command || offered_.contains(*vote.command), "Accepted a command nobody submitted");
      const auto key = std::pair{slot, vote.ballot};
      const auto [entry, fresh] = proposals_.try_emplace(key, vote.command);
      Check(fresh || entry->second == vote.command, "Ballot owner issued two commands for a slot");

      auto& peers = voters_[key];
      peers.insert(options.peer);
      if (peers.size() >= options.quorum.accept_count) {
        const auto [chosen, first] = decisions_.try_emplace(slot, vote.command);
        Check(first || chosen->second == vote.command, "Two commands chosen in one slot");
      }
    }
    old = std::move(next);
  }

  void Delivered(const Decision& decision, Slot previous) const {
    Check(decision.slot == previous + 1, "Application skipped or repeated a slot");
    Check(decisions_.contains(decision.slot), "Application ran before a quorum saved the command");
    Check(decisions_.at(decision.slot) == decision.command, "Application learned the wrong value");
  }

  Slot LastChoice() const { return decisions_.empty() ? 0 : decisions_.rbegin()->first; }

 private:
  using Key = std::pair<Slot, Ballot>;
  std::set<std::string> offered_;
  std::map<Peer, Disk> disks_;
  std::map<Key, Command> proposals_;
  std::map<Key, std::set<Peer>> voters_;
  std::map<Slot, Command> decisions_;
};

}  // namespace quorumkit::paxos::test
