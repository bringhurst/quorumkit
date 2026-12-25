#pragma once

#include <algorithm>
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

  // Predict the ticket from the last image before the call. A prepared
  // leader already voted through every slot it recovered. A stale leader
  // may mark an earlier slot, in which case its marker must lose.
  ReadBarrier Read(const Options& options) {
    const auto& disk = disks_.at(options.peer);
    const auto ballot = disk.promised;
    const Slot slot = disk.accepted.empty() ? 1 : disk.accepted.rbegin()->first + 1;
    Check(ballot != 0 && Owner(options, ballot), "Read without a local promise");
    Check(reads_.emplace(Key{slot, ballot}, completed_).second, "Read ticket reused");
    return {options.group, slot, ballot};
  }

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
      const auto& command = vote.value.command;
      Check(!command || offered_.contains(*command), "Accepted a command nobody submitted");
      if (vote.value.origin != 0) {
        Check(reads_.contains({slot, vote.value.origin}), "Marker without a read");
      }
      const auto key = std::pair{slot, vote.ballot};
      if (Owner(options, vote.ballot)) {
        Adoption(options, slot, vote);
      } else {
        Check(proposals_.contains(key), "Vote before the owner's proposal");
      }

      const auto [entry, fresh] = proposals_.try_emplace(key, vote.value);
      Check(fresh || entry->second == vote.value, "Ballot owner issued two commands for a slot");

      auto& peers = voters_[key];
      peers.insert(options.peer);
      if (peers.size() >= options.quorum.accept_count) {
        const auto [chosen, first] = decisions_.try_emplace(slot, vote.value);
        Check(first || chosen->second == vote.value, "Two commands chosen in one slot");
        if (vote.value.origin != 0) {
          Check(reads_.at({slot, vote.value.origin}) < slot, "Read missed a completed prefix");
        }
      }
    }
    old = std::move(next);
  }

  void Delivered(const std::string& group, const Decision& decision, Slot previous) {
    Check(decision.slot == previous + 1, "Application skipped or repeated a slot");
    Check(decisions_.contains(decision.slot), "Application ran before a quorum saved the command");
    const auto& chosen = decisions_.at(decision.slot);
    Check(chosen.command == decision.command, "Application learned the wrong value");
    if (chosen.origin == 0) {
      Check(!decision.barrier, "Read finished on an order or hole");
    } else {
      Check(decision.barrier == ReadBarrier{group, decision.slot, chosen.origin}, "Wrong ticket finished a read");
    }
    completed_ = std::max(completed_, decision.slot);
  }

  Slot LastChoice() const { return decisions_.empty() ? 0 : decisions_.rbegin()->first; }

  bool Chosen(const ReadBarrier& ticket) const {
    const auto at = decisions_.find(ticket.slot);
    return at != decisions_.end() && at->second.origin == ticket.ballot;
  }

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
    Check(!latest || proposal.value == latest->value, "Proposal ignored the highest reported vote");
    if (!latest && proposal.value.origin != 0) {
      Check(proposal.value.origin == proposal.ballot, "New marker carries an old ballot");
    }
  }

  using Key = std::pair<Slot, Ballot>;
  std::map<std::pair<Ballot, Peer>, Votes> promises_;
  std::map<Ballot, std::map<Peer, Votes>> reports_;
  std::set<std::string> offered_;
  std::map<Peer, Disk> disks_;
  std::map<Key, Value> proposals_;
  std::map<Key, std::set<Peer>> voters_;
  std::map<Slot, Value> decisions_;
  Slot completed_ = 0;
  std::map<Key, Slot> reads_;
};

}  // namespace quorumkit::paxos::test
