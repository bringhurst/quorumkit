#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "quorumkit/paxos/driver.hpp"

namespace quorumkit::paxos::ring {

// Who can announce Steve? On the path ABCDE in a group of five, ABC
// vote. C announces. DE carry the news back to AB. See Ring Paxos,
// section 4.3, Algorithm 3. This drawing has one slot and one fixed
// group. Every hop carries the full command.
using Path = std::vector<uint8_t>;

struct Group {
  std::string name;  // Unique to this drawing and membership.
  Peer peer;
  uint64_t size;  // 1 to 64 honest peers numbered from zero.
};

struct Route {
  Ballot ballot = 0;
  Path path;

  bool operator==(const Route&) const = default;
};

struct Status {
  Route pinned;          // The promise on disk. Empty before the first prepare.
  Ballot accepted;       // Last vote on disk, zero for none.
  std::size_t promises;  // Replies so far when preparing here.
  bool delivered;        // This handle has released slot one.
};

struct Step {
  std::vector<Packet> outgoing;
  std::vector<Decision> ready;  // Apply each command before answering a caller.

  // Last successful voting or decision hop in this step. A relay
  // repeats the complete prefix. A prepare leaves both fields empty.
  Route route;
  Path passed;
};

// One thread drives the peer and authenticates each immediate sender.
// Give it exclusive use of the store until close. After a failed save,
// discard the peer. Reopen the latest complete image and start with an
// empty learner. Use application receipts to handle replay across restarts.
class Unicast {
 public:
  static Unicast Create(Group group, Store& store);
  static Unicast Reopen(Group group, Store& store);
  ~Unicast();
  Unicast(Unicast&&) noexcept;

  Unicast(const Unicast&) = delete;
  Unicast& operator=(const Unicast&) = delete;

  [[nodiscard]] Status GetStatus() const;

  // Start above the saved promise and any higher ballot seen since open.
  // The path starts here and lists a majority of voters, then any relays.
  // A previous vote can displace the proposed command. Compare the
  // decision with the original request.
  [[nodiscard]] Step Propose(Path path, std::string_view command);

  // Drop malformed packets and unexpected senders. A delayed decision
  // still travels on its original route. A duplicate can repeat the send.
  [[nodiscard]] Step Receive(Peer authenticated_sender, std::string_view packet);

  // The coordinator starts a new ballot for missing promises or repeats
  // its first vote to repair any later hop. Other peers wait for delivery.
  [[nodiscard]] Step Retry();

 private:
  class State;
  explicit Unicast(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

}  // namespace quorumkit::paxos::ring
