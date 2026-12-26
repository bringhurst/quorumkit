#include "quorumkit/paxos/ring/unicast.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <stdexcept>
#include <utility>

#include "../host.hpp"
#include "records.hpp"

namespace quorumkit::paxos::ring {
namespace {

// What if B saves Steve and stops before sending it to C? A can repeat
// the first hop. B needs its disk to continue. Changing the path starts
// a fresh ballot. See Ring Paxos, sections 4.3 and 4.4, Algorithm 3.
struct Campaign {
  std::string fresh;
  std::map<Peer, Vote> replies;
  bool preempted = false;
};

}  // namespace

class Unicast::State {
 public:
  enum class Open { kCreate, kReopen };

  State(Group group, Store& store, Open open) : group_(std::move(group)), lease_(store) {
    if (group_.name.empty() || group_.name.size() > kMaxGroupBytes || group_.size > 64 || group_.peer >= group_.size) {
      throw std::invalid_argument("Invalid ring group or peer");
    }

    const auto image = store.Load();
    if (open == Open::kCreate) {
      if (image) {
        throw std::logic_error("Ring store already has an image");
      }
      Save();
      return;
    }

    if (!image) {
      throw std::runtime_error("Missing ring image");
    }
    disk_ = Recover(group_, *image);
    highest_ = disk_.pinned.ballot;
  }

  Status GetStatus() const {
    CheckRunning();
    return {disk_.pinned, disk_.vote.ballot, campaign_ ? campaign_->replies.size() : 0, decision_.has_value()};
  }

  Step Propose(Path path, std::string_view command) {
    CheckRunning();
    const Route route{NextBallot(group_.peer, group_.size, highest_), std::move(path)};
    if (command.size() > kMaxCommandBytes ||
        !quorumkit_paxos_ring_prepare(View(group_, route), group_.peer, group_.peer, disk_.pinned.ballot)) {
      throw std::invalid_argument("Invalid ring path or command");
    }

    // Retry can borrow the old campaign's command. Copy it before
    // replacing that campaign. Save the promise before sending prepares.
    Campaign next{std::string(command), {}};
    Change change(running_);
    Pin(route);
    campaign_ = std::move(next);

    Step step;
    for (size_t i = 1; i < Voters(); ++i) {
      Send(step, route.path[i], {Kind::kPrepare, route});
    }
    Collect(step, group_.peer, disk_.vote);
    return step;
  }

  Step Receive(Peer sender, std::string_view packet) {
    CheckRunning();
    auto message = DecodeMessage(group_, sender, packet);
    if (!message) {
      return {};
    }

    Change change(running_);
    Step step;
    const auto& route = message->route;
    switch (message->kind) {
      case Kind::kPrepare:
        Prepare(step, sender, route);
        break;
      case Kind::kPromise:
        if (campaign_ && !campaign_->preempted && route == disk_.pinned) {
          Collect(step, sender, message->vote);
        }
        break;
      case Kind::kPreempted:
        // B can answer after A has moved to a path that skips B.
        // Use B's promise when picking the next ballot on any path.
        highest_ = std::max(highest_, message->floor);
        if (campaign_ && route == disk_.pinned) {
          campaign_->preempted = true;
        }
        break;
      case Kind::kVote:
        Advance(step, sender, std::move(*message));
        break;
      case Kind::kDecision:
        if (quorumkit_paxos_ring_notice(View(group_, *message), group_.peer, sender)) {
          highest_ = std::max(highest_, route.ballot);
          Announce(step, *message);
        }
        break;
    }
    return step;
  }

  Step Retry() {
    CheckRunning();
    const auto& route = disk_.pinned;
    if (campaign_) {
      return Propose(route.path, campaign_->fresh);
    }
    if (route.path.empty() || route.path.front() != group_.peer || disk_.vote.ballot != route.ballot) {
      return {};
    }

    // Even after a restart the owner's saved vote has one command and
    // one route. Repeat that first hop to repair a lost announcement.
    Change change(running_);
    Step step;
    Advance(step, QUORUMKIT_PAXOS_RING_LOCAL, {Kind::kVote, route, disk_.vote});
    return step;
  }

 private:
  void CheckRunning() const {
    if (!running_) {
      throw Stopped();
    }
  }

  size_t Voters() const { return group_.size / 2 + 1; }

  void Send(Step& step, Peer to, const Message& message) const {
    step.outgoing.push_back({to, EncodeMessage(group_, message)});
  }

  void Save() { lease_.store.Save(EncodeImage(group_, disk_)); }

  void Pin(const Route& route) {
    campaign_.reset();
    highest_ = std::max(highest_, route.ballot);
    disk_.pinned = route;
    Save();
  }

  void Prepare(Step& step, Peer sender, const Route& route) {
    if (quorumkit_paxos_ring_prepare(View(group_, route), group_.peer, sender, disk_.pinned.ballot)) {
      Pin(route);
      Send(step, sender, {Kind::kPromise, route, disk_.vote});
    } else if (route.ballot < disk_.pinned.ballot) {
      Send(step, sender, {Kind::kPreempted, route, {}, {}, disk_.pinned.ballot});
    }
  }

  // Freeze the first reply from each voter. B can reply after C.
  // The proposer rule sees the replies in the order A, B, C.
  void Collect(Step& step, Peer peer, const Vote& vote) {
    auto& replies = campaign_->replies;
    replies.emplace(peer, vote);
    if (replies.size() != Voters()) {
      return;
    }

    const auto& route = disk_.pinned;
    std::vector<quorumkit_paxos_promise> promises;
    for (size_t i = 0; i < Voters(); ++i) {
      const auto voter = route.path[i];
      promises.push_back({voter, route.ballot, replies.at(voter).ballot});
    }

    Peer source;
    if (!quorumkit_paxos_ring_select(View(group_, route), promises.data(), promises.size(), &source)) {
      throw std::logic_error("Invalid ring promises");
    }
    Vote selected{route.ballot, source == group_.size ? campaign_->fresh : replies.at(source).command};
    campaign_.reset();
    Advance(step, QUORUMKIT_PAXOS_RING_LOCAL, {Kind::kVote, route, std::move(selected)});
  }

  void Advance(Step& step, Peer sender, Message message) {
    const auto& old = disk_.vote;
    if (!quorumkit_paxos_ring_advance(View(group_, disk_.pinned), group_.peer, sender, View(group_, message),
                                      old.ballot, old.command == message.vote.command)) {
      return;
    }

    // The prefix can grow only after our vote survives a crash. A
    // duplicate at the same position can use that save again.
    if (old.ballot != message.vote.ballot) {
      disk_.vote = message.vote;
      Save();
    }
    message.passed.push_back(group_.peer);
    if (quorumkit_paxos_ring_complete(View(group_, message), group_.peer)) {
      message.kind = Kind::kDecision;
      Announce(step, message);
      return;
    }

    Send(step, message.route.path.at(message.passed.size()), message);
    step.route = std::move(message.route);
    step.passed = std::move(message.passed);
  }

  // C starts the announcement. DEAB relay on the original path, even
  // after a new promise. Stop just before returning to C.
  void Announce(Step& step, const Message& message) {
    const auto& command = message.vote.command;
    if (!decision_) {
      decision_ = command;
      step.ready.push_back({1, command});
    } else if (*decision_ != command) {
      throw std::logic_error("Conflicting ring decisions");
    }

    step.route = message.route;
    step.passed = message.passed;
    const auto& path = message.route.path;
    const auto here = std::find(path.begin(), path.end(), group_.peer);
    const auto next = (here - path.begin() + 1) % path.size();
    if (next != Voters() - 1) {
      Send(step, path[next], message);
    }
  }

  Group group_;
  StoreLease<Store> lease_;
  bool running_ = true;
  Disk disk_;
  Ballot highest_ = 0;
  std::optional<Campaign> campaign_;
  std::optional<std::string> decision_;
};

Unicast Unicast::Create(Group group, Store& store) {
  return Unicast(std::make_unique<State>(std::move(group), store, State::Open::kCreate));
}

Unicast Unicast::Reopen(Group group, Store& store) {
  return Unicast(std::make_unique<State>(std::move(group), store, State::Open::kReopen));
}

Unicast::Unicast(std::unique_ptr<State> state) : state_(std::move(state)) {}
Unicast::~Unicast() = default;
Unicast::Unicast(Unicast&&) noexcept = default;
Status Unicast::GetStatus() const { return state_->GetStatus(); }
Step Unicast::Propose(Path path, std::string_view command) { return state_->Propose(std::move(path), command); }
Step Unicast::Receive(Peer sender, std::string_view packet) { return state_->Receive(sender, packet); }
Step Unicast::Retry() { return state_->Retry(); }

}  // namespace quorumkit::paxos::ring
