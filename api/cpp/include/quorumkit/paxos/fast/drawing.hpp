#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "quorumkit/paxos/driver.hpp"
#include "quorumkit/paxos/fast.h"

namespace quorumkit::paxos::fast {

// What if B hears Shirley first and the other four hear Steve? Give
// each voter the two proposals in its own order of arrival. Recover with
// three promises. See Fast Paxos, sections 3.1 to 3.3 and Figure 2.
struct Group {
  std::string name;  // Unique to this drawing, membership and voting policy.
  Peer peer;
  quorumkit_paxos_fast_configuration quorum;
};

inline constexpr std::size_t kMaxRecordBytes = 2048;  // One disk image or one packet.

struct Status {
  Ballot promised;   // Highest promise on disk. Zero before the first save of a round.
  Ballot accepted;   // Round of the last vote on disk, zero for none.
  Ballot preparing;  // This peer is collecting promises, zero when idle.
  Ballot open;       // This voter can hear direct proposals, zero otherwise.
  bool delivered;    // This handle has released the decision.
};

struct Step {
  std::vector<Packet> outgoing;
  std::vector<Decision> ready;  // At most one command, always in slot one.
};

// One thread drives one peer in a fixed group of 1 to 64 honest voters.
// Give it exclusive use of the store until close. Discard the handle on
// a failed save. Reopen the latest complete image with an empty learner.
// Match the decision with the request before issuing a receipt. Keep the
// receipt across restarts so learning the same decision again is safe.
class Drawing {
 public:
  static Drawing Create(Group group, Store& store);
  static Drawing Reopen(Group group, Store& store);
  ~Drawing();
  Drawing(Drawing&&) noexcept;

  Drawing(const Drawing&) = delete;
  Drawing& operator=(const Drawing&) = delete;

  [[nodiscard]] Status GetStatus() const;

  // Prepare an odd round. If recovery forces a command, send it to
  // the voters. Otherwise invite the applicants to propose directly.
  [[nodiscard]] Step OpenFast();

  // Deliver an applicant's proposal at this voter for this drawing.
  // Route it to each voter separately. Drop it until the authenticated
  // invitation arrives. The first saved command wins here in this round.
  [[nodiscard]] Step Propose(Ballot round, std::string_view command);

  // Prepare a fresh even round after a collision or a missing decision.
  // Earlier votes can force a different command. Both calls that start
  // rounds can throw BallotsExhausted before changing the peer.
  [[nodiscard]] Step Recover(std::string_view command);

  // Authenticate the immediate sender before passing in a peer packet.
  // Drop damaged packets, wrong groups and unexpected senders.
  [[nodiscard]] Step Receive(Peer authenticated_sender, std::string_view packet);

  // Start a fresh prepare while waiting for promises. Repeat an issued
  // invitation or a saved vote. A restart forgets all invitations.
  [[nodiscard]] Step Retry();

 private:
  class State;
  explicit Drawing(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

}  // namespace quorumkit::paxos::fast
