#pragma once

#include <optional>
#include <utility>

#include "records.hpp"

namespace quorumkit::paxos {

// B's last vote is for Alice at slot 300. C has received 256 earlier
// votes. Can C treat slot 300 as empty if B erases it during the copy?
// Freeze one table at the promise. See Paxos Made Simple, section 2.2.
struct PinnedVotes {
  Ballot ballot;
  Votes votes;
  std::optional<CopyId> copy;

  // Zero starts the transfer. A retry names the last vote received.
  // Use slot numbers so a hole costs no bytes.
  std::optional<Message> Read(Ballot requested, Slot after) const {
    if (requested != ballot || (after != 0 && !votes.contains(after))) {
      return std::nullopt;
    }

    auto next = votes.upper_bound(after);
    if (next == votes.end()) {
      return std::nullopt;
    }

    Message page{Kind::kVotePage, ballot, after};
    page.last = votes.rbegin()->first;
    page.copy = copy;
    while (next != votes.end() && page.votes.size() < kSendWindow) {
      page.votes.insert(page.votes.end(), *next);
      ++next;
    }
    return page;
  }
};

// One row for each voter in the frozen prepare quorum. A complete
// promise can arrive in a single message, including the local promise.
struct Row {
  Votes votes;
  std::optional<CopyId> copy;
  Slot last;

  bool More() const { return last != 0 && votes.rbegin()->first < last; }

  bool Append(Message page) {
    if (!More() || page.slot != votes.rbegin()->first || page.last != last || page.copy != copy) {
      return false;
    }
    votes.merge(page.votes);
    return true;
  }
};

}  // namespace quorumkit::paxos
