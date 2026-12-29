#include "quorumkit/paxos/fast/drawing.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <utility>

#include "../host.hpp"
#include "records.hpp"

namespace quorumkit::paxos::fast {
namespace {

// What survives if A invites both applicants and immediately crashes?
// Each voter keeps its promise and vote. An old invitation can still
// arrive. A must start a fresh round to issue another invitation.
// See Fast Paxos, sections 3.1 to 3.3.
struct Prepare {
  std::optional<std::string> fresh;  // Absent when opening a fast round.
  std::map<Peer, Vote> replies;
};

struct Opening {
  Peer sender;
  Ballot round;
};

quorumkit_paxos_fast_command View(std::string_view command) {
  return {reinterpret_cast<const uint8_t*>(command.data()), command.size()};
}

quorumkit_paxos_fast_vote View(const Vote& vote) { return {vote.round, View(vote.command)}; }

void CheckCommand(std::string_view command) {
  static_assert(kMaxCommandBytes == QUORUMKIT_PAXOS_FAST_MAX_BYTES);
  if (command.size() > kMaxCommandBytes) {
    throw std::invalid_argument("Fast Paxos command too large");
  }
}

// The C rule can point into any reply. Copy the selected command
// before dropping the prepare table. A null pointer allows either proposal.
Message Select(const Group& group, Ballot round, const Prepare& prepare) {
  std::vector<quorumkit_paxos_fast_promise> replies;
  for (const auto& [peer, vote] : prepare.replies) {
    replies.push_back({peer, round, View(vote)});
  }

  const auto fresh = prepare.fresh ? View(*prepare.fresh) : quorumkit_paxos_fast_command{};
  const quorumkit_paxos_fast_command* fixed;
  if (!quorumkit_paxos_fast_invite(group.quorum, group.peer, round, replies.data(), replies.size(),
                                   prepare.fresh ? &fresh : nullptr, &fixed)) {
    throw std::logic_error("Invalid Fast Paxos promises");
  }
  if (!fixed) {
    return {Kind::kOpen, round};
  }

  return {Kind::kAccept, round, {round, std::string(reinterpret_cast<const char*>(fixed->bytes), fixed->size)}};
}

}  // namespace

class Drawing::State {
 public:
  enum class Open { kCreate, kReopen };

  State(Group group, Store& store, Open open) : group_(std::move(group)), lease_(store) {
    if (group_.name.empty() || group_.name.size() > kMaxGroupBytes || group_.peer >= group_.quorum.size ||
        !quorumkit_paxos_fast_valid(group_.quorum)) {
      throw std::invalid_argument("Invalid Fast Paxos drawing");
    }

    heard_.resize(group_.quorum.size);
    const auto image = store.Load();
    if (open == Open::kCreate) {
      if (image) {
        throw std::logic_error("Fast Paxos store already has an image");
      }
      Save();
      return;
    }

    if (!image) {
      throw std::runtime_error("Missing Fast Paxos image");
    }
    disk_ = DecodeImage(group_, *image);
    highest_ = disk_.promised;
  }

  Status GetStatus() const {
    CheckRunning();
    return {disk_.promised, disk_.vote.round, prepare_ ? disk_.promised : 0, opening_.round, decision_.has_value()};
  }

  Step Start(std::optional<std::string_view> command) {
    CheckRunning();
    if (command) {
      CheckCommand(*command);
    }

    const auto kind = command ? QUORUMKIT_PAXOS_CLASSIC_ROUND : QUORUMKIT_PAXOS_FAST_ROUND;
    Ballot round;
    if (!quorumkit_paxos_fast_next_round(group_.quorum.size, group_.peer, highest_, kind, &round)) {
      throw std::logic_error("Invalid Fast Paxos round request");
    }
    if (round == 0) {
      throw BallotsExhausted();
    }

    if (!quorumkit_paxos_fast_prepare(group_.quorum, group_.peer, group_.peer, disk_.promised, round)) {
      throw std::logic_error("Invalid Fast Paxos round");
    }

    // Retry may refer to the old prepare. Copy the name before replacing it.
    Prepare next{std::optional<std::string>(command), {}};
    Change change(running_);
    Promise(round);
    prepare_ = std::move(next);

    Step step;
    Broadcast(step, {Kind::kPrepare, round});
    Collect(step, group_.peer, disk_.vote);
    return step;
  }

  Step Propose(Ballot round, std::string_view command) {
    CheckRunning();
    CheckCommand(command);
    if (round == 0 || round != opening_.round) {
      return {};
    }

    Change change(running_);
    Step step;
    Cast(step, opening_.sender, {round, std::string(command)}, nullptr);
    return step;
  }

  Step Receive(Peer sender, std::string_view packet) {
    CheckRunning();
    const auto message = DecodeMessage(group_, sender, packet);
    if (!message) {
      return {};
    }

    Change change(running_);
    Step step;
    const auto round = message->round;
    switch (message->kind) {
      case Kind::kPrepare:
        if (quorumkit_paxos_fast_prepare(group_.quorum, group_.peer, sender, disk_.promised, round)) {
          Promise(round);
          Send(step, sender, {Kind::kPromise, round, disk_.vote});
        } else if (round < disk_.promised) {
          Send(step, sender, {Kind::kPreempted, round, {}, disk_.promised});
        }
        break;
      case Kind::kPromise:
        if (prepare_ && round == disk_.promised) {
          Collect(step, sender, message->vote);
        }
        break;
      case Kind::kPreempted:
        Observe(message->floor);
        break;
      case Kind::kOpen:
      case Kind::kAccept:
        if (round < disk_.promised) {
          Send(step, sender, {Kind::kPreempted, round, {}, disk_.promised});
        } else if (round >= highest_) {
          Observe(round);
          Invite(step, sender, *message);
        }
        break;
      case Kind::kVoted:
        Observe(round);
        Hear(step, sender, message->vote);
        break;
    }
    return step;
  }

  Step Retry() {
    CheckRunning();
    if (prepare_) {
      return Start(prepare_->fresh);
    }

    Change change(running_);
    Step step;
    if (issued_) {
      Broadcast(step, *issued_);
    }
    if (disk_.vote.round != 0) {
      Report(step);
    }
    return step;
  }

 private:
  void CheckRunning() const {
    if (!running_) {
      throw Stopped();
    }
  }

  void Save() { lease_.store.Save(EncodeImage(group_, disk_)); }

  void Send(Step& step, Peer to, const Message& message) const {
    step.outgoing.push_back({to, EncodeMessage(group_, message)});
  }

  void Broadcast(Step& step, const Message& message) const {
    const auto packet = EncodeMessage(group_, message);
    for (Peer peer = 0; peer < group_.quorum.size; ++peer) {
      if (peer != group_.peer) {
        step.outgoing.push_back({peer, packet});
      }
    }
  }

  void Observe(Ballot round) {
    if (round > highest_) {
      highest_ = round;
      prepare_.reset();
      issued_.reset();
      opening_ = {};
    }
  }

  void Promise(Ballot round) {
    Observe(round);
    disk_.promised = round;
    Save();
  }

  void Collect(Step& step, Peer peer, const Vote& vote) {
    prepare_->replies.emplace(peer, vote);

    const auto& q = group_.quorum;
    if (!quorumkit_paxos_prepare_full({q.size, q.prepare_count, q.classic_count}, prepare_->replies.size())) {
      return;
    }

    issued_ = Select(group_, disk_.promised, *prepare_);
    prepare_.reset();
    Broadcast(step, *issued_);
    Invite(step, group_.peer, *issued_);
  }

  void Invite(Step& step, Peer sender, const Message& message) {
    if (message.kind == Kind::kOpen) {
      opening_ = {sender, message.round};
      if (disk_.vote.round == message.round) {
        Report(step);
      }
      return;
    }

    const auto fixed = View(message.vote.command);
    Cast(step, sender, message.vote, &fixed);
  }

  void Cast(Step& step, Peer sender, const Vote& vote, const quorumkit_paxos_fast_command* fixed) {
    if (!quorumkit_paxos_fast_cast(group_.quorum, group_.peer, sender, disk_.promised, View(disk_.vote), fixed,
                                   View(vote))) {
      return;
    }

    if (disk_.vote.round != vote.round) {
      disk_ = {vote.round, vote};
      Save();
    }
    Report(step);
  }

  void Report(Step& step) {
    Broadcast(step, {Kind::kVoted, disk_.vote.round, disk_.vote});
    Hear(step, group_.peer, disk_.vote);
  }

  // Keep at most one report per voter. A newer report can delay learning
  // a past decision. A fresh prepare still has to carry that decision forward.
  void Hear(Step& step, Peer sender, const Vote& vote) {
    if (heard_[sender].round >= vote.round) {
      return;
    }
    heard_[sender] = vote;

    uint64_t mask = 0;
    for (Peer peer = 0; peer < heard_.size(); ++peer) {
      if (heard_[peer] == vote) {
        mask |= uint64_t{1} << peer;
      }
    }
    if (!quorumkit_paxos_fast_learned(group_.quorum, vote.round, mask)) {
      return;
    }

    if (!decision_) {
      decision_ = vote.command;
      step.ready.push_back({1, vote.command});
    } else if (*decision_ != vote.command) {
      throw std::logic_error("Conflicting Fast Paxos decisions");
    }
  }

  Group group_;
  StoreLease<Store> lease_;
  bool running_ = true;
  Disk disk_;
  Ballot highest_ = 0;
  std::optional<Prepare> prepare_;
  std::optional<Message> issued_;
  Opening opening_{};
  std::vector<Vote> heard_;
  std::optional<std::string> decision_;
};

Drawing Drawing::Create(Group group, Store& store) {
  return Drawing(std::make_unique<State>(std::move(group), store, State::Open::kCreate));
}

Drawing Drawing::Reopen(Group group, Store& store) {
  return Drawing(std::make_unique<State>(std::move(group), store, State::Open::kReopen));
}

Drawing::Drawing(std::unique_ptr<State> state) : state_(std::move(state)) {}
Drawing::~Drawing() = default;
Drawing::Drawing(Drawing&&) noexcept = default;
Status Drawing::GetStatus() const { return state_->GetStatus(); }
Step Drawing::OpenFast() { return state_->Start(std::nullopt); }
Step Drawing::Propose(Ballot round, std::string_view command) { return state_->Propose(round, command); }
Step Drawing::Recover(std::string_view command) { return state_->Start(command); }
Step Drawing::Receive(Peer sender, std::string_view packet) { return state_->Receive(sender, packet); }
Step Drawing::Retry() { return state_->Retry(); }

}  // namespace quorumkit::paxos::fast
