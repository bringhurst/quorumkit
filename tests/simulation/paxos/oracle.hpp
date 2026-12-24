#pragma once

#include <map>
#include <set>
#include <utility>

#include "reference.hpp"

namespace quorumkit::paxos::test {

// What if the leader dies before a single acknowledgment arrives? Look at
// the disks. Keep every vote ever saved, including the ones a later ballot
// overwrote. Count voters independently of the driver's bit mask.
class Oracle {
 public:
  void Offered(const std::string& command) { offered_.insert(command); }

  void Received(const Options& options, Peer from, std::string_view bytes) {
    const auto reply = Reference::Promise(options, from, bytes);
    if (!reply) {
      return;
    }

    const auto ballot = reply->promised;
    const auto saved = promises_.find({ballot, from});
    Check(saved != promises_.end() && saved->second == reply->accepted, "Promise disagrees with its saved votes");
    auto& quorum = reports_[ballot];
    if (quorum.size() < options.quorum.prepare_count) {
      quorum.emplace(from, reply->accepted);
    }
  }

  void Saved(const Options& options, std::string_view image) {
    auto next = Reference::Image(options, image);
    auto& old = disks_[options.peer];
    Check(old.promised <= next.promised, "Promise moved backwards");
    for (const auto& [slot, vote] : old.accepted) {
      Check(next.accepted.contains(slot), "Disk forgot a slot");
      Check(vote.ballot <= next.accepted.at(slot).ballot, "Vote moved backwards");
    }

    // The proposer saves its own promise before sending a prepare.
    // Other peers can accept without first seeing that prepare.
    if (old.promised < next.promised && next.accepted == old.accepted) {
      promises_.emplace(std::pair{next.promised, options.peer}, next.accepted);
      if (Owner(options, next.promised)) {
        reports_[next.promised].emplace(options.peer, next.accepted);
      }
    }

    for (const auto& [slot, vote] : next.accepted) {
      if (old.accepted.contains(slot) && old.accepted.at(slot) == vote) {
        continue;
      }
      Check(vote.ballot == next.promised, "New vote below the promise");
      Check(!vote.command || offered_.contains(*vote.command), "Accepted a command nobody submitted");
      const auto key = std::pair{slot, vote.ballot};
      if (Owner(options, vote.ballot)) {
        Adoption(options, slot, vote);
      } else {
        Check(proposals_.contains(key), "Vote before the owner's proposal");
      }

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
  static bool Owner(const Options& options, Ballot ballot) {
    return (ballot - 1) % options.quorum.size == options.peer;
  }

  // Paxos Made Simple, section 2.2. Freeze the first distinct promises.
  // A late promise can contain a different vote for this slot.
  void Adoption(const Options& options, Slot slot, const Vote& proposal) const {
    const auto reports = reports_.find(proposal.ballot);
    Check(reports != reports_.end() && reports->second.size() == options.quorum.prepare_count,
          "Proposal before a prepare quorum");

    const Vote* latest = nullptr;
    for (const auto& [peer, votes] : reports->second) {
      const auto found = votes.find(slot);
      if (found != votes.end() && (!latest || found->second.ballot > latest->ballot)) {
        latest = &found->second;
      }
    }
    Check(!latest || proposal.command == latest->command, "Proposal ignored the highest reported vote");
  }

  using Key = std::pair<Slot, Ballot>;
  std::map<std::pair<Ballot, Peer>, Votes> promises_;
  std::map<Ballot, std::map<Peer, Votes>> reports_;
  std::set<std::string> offered_;
  std::map<Peer, Disk> disks_;
  std::map<Key, Command> proposals_;
  std::map<Key, std::set<Peer>> voters_;
  std::map<Slot, Command> decisions_;
};

}  // namespace quorumkit::paxos::test
