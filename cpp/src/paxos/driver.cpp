#include "quorumkit/paxos/driver.hpp"

#include <algorithm>
#include <exception>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>

#include "records.hpp"

namespace quorumkit::paxos {
namespace {

// A owns 1, 4, 7 in a three-peer group. If B has promised 5, which
// ballot should A try? Jump to 7 and check for exhaustion before adding.
Ballot NextBallot(const Options& options, Ballot floor) {
  const auto size = options.quorum.size;
  const auto offset = (options.peer + size - floor % size) % size + 1;
  if (offset > std::numeric_limits<Ballot>::max() - floor) {
    throw BallotsExhausted();
  }
  return floor + offset;
}

// Each slot has its own set of replies. A peer can accept slot 2 before
// it hears about slot 1. See Paxos Made Simple, section 3.
struct Proposal {
  Entry entry;
  uint64_t accepted_by = 0;
  bool chosen = false;
};

}  // namespace

class Driver::State {
 public:
  enum class Open { kCreate, kReopen };

  State(Options options, Store& store, Open open) : options_(std::move(options)), lease_(store) {
    if (options_.group.empty() || options_.group.size() > kMaxGroupBytes || options_.peer >= options_.quorum.size ||
        !quorumkit_paxos_valid(options_.quorum)) {
      throw std::invalid_argument("Invalid Paxos group or peer");
    }

    const auto image = store.Load();
    if (open == Open::kCreate) {
      if (image) {
        throw std::logic_error("Paxos store already has an image");
      }
      Persist();
      return;
    }

    // A voter that forgot its promise could vote again in a past ballot.
    if (!image) {
      throw std::runtime_error("Missing Paxos image");
    }
    disk_ = Recover(options_, *image);
    highest_ = disk_.promised;
  }

  Status GetStatus() const {
    CheckRunning();
    return {phase_, ballot_, disk_.promised, delivered_};
  }

  Step Prepare() {
    CheckRunning();
    const auto next = NextBallot(options_, highest_);

    Change change(running_);
    Observe(next);
    ballot_ = next;
    phase_ = Phase::kPreparing;

    // Save our own promise before exposing the ballot. After a crash,
    // NextBallot will skip every ballot we could already have used.
    if (!Promise(next)) {
      throw std::logic_error("Could not prepare a fresh ballot");
    }

    Step step;
    Broadcast(step, {Kind::kPrepare, next});
    Collect(step, options_.peer, disk_.accepted);
    return step;
  }

  Step Submit(std::string_view command) {
    const Slot slot = NextSlot();
    if (command.size() > kMaxCommandBytes) {
      throw std::invalid_argument("Paxos command exceeds 1024 bytes");
    }

    Change change(running_);
    Step step;
    step.submitted = slot;
    Issue(step, slot, std::string(command), SendTime::kNow);
    Persist();
    return step;
  }

  Step BeginReadBarrier() {
    const Slot slot = NextSlot();
    Change change(running_);
    Step step;
    step.started_read = ReadBarrier{options_.group, slot, ballot_};
    Issue(step, slot, Marker{ballot_}, SendTime::kNow);
    Persist();
    return step;
  }

  Step Receive(Peer peer, std::string_view bytes) {
    CheckRunning();
    auto incoming = DecodeMessage(options_, peer, bytes);
    if (!incoming) {
      return {};
    }

    Change change(running_);
    auto& message = *incoming;
    Step step;
    switch (message.kind) {
      case Kind::kPrepare:
        if (Promise(message.ballot)) {
          Send(step, peer, {Kind::kPromise, message.ballot, 0, {}, disk_.accepted});
        } else {
          Send(step, peer, {Kind::kPreempted, disk_.promised});
        }
        break;
      case Kind::kPromise:
        if (phase_ == Phase::kPreparing && message.ballot == ballot_) {
          Collect(step, peer, std::move(message.votes));
        }
        break;
      case Kind::kAccept:
        if (Accept(message.slot, message.ballot, message.entry)) {
          Persist();
          Send(step, peer, {Kind::kAccepted, message.ballot, message.slot});
        } else {
          Send(step, peer, {Kind::kPreempted, disk_.promised});
        }
        break;
      case Kind::kAccepted:
        if (phase_ == Phase::kLeader && message.ballot == ballot_) {
          Count(step, peer, message.slot, SendTime::kNow);
        }
        break;
      case Kind::kDecision:
        // A delayed decision still counts after a change of leader.
        Observe(message.ballot);
        Learn(step, message.slot, message.entry);
        break;
      case Kind::kPreempted:
        Observe(message.ballot);
        break;
    }
    return step;
  }

  Step Retry() {
    CheckRunning();
    if (phase_ == Phase::kPreparing) {
      // The original promise might have been lost. A new ballot gets a
      // fresh disk image from every peer that answers.
      return Prepare();
    }

    Step step;
    if (options_.quorum.size == 1) {
      return step;
    }

    auto current = proposals_.lower_bound(resume_);
    for (Slot sent = 0; current != proposals_.end() && sent < kSendWindow; ++sent, ++current) {
      const auto& [slot, proposal] = *current;
      const auto kind = proposal.chosen ? Kind::kDecision : Kind::kAccept;
      Broadcast(step, {kind, ballot_, slot, proposal.entry});
    }

    step.more = current != proposals_.end();
    resume_ = step.more ? current->first : 1;
    return step;
  }

 private:
  enum class SendTime { kNow, kOnRetry };

  struct Lease {
    explicit Lease(Store& store) : store(store) {
      if (store.open_.test_and_set()) {
        throw std::logic_error("Paxos store already open");
      }
    }
    ~Lease() { store.open_.clear(); }
    Store& store;
  };

  // What if the host runs out of memory while we build a reply? A
  // half-built step can have votes in memory that never reached disk.
  // Refuse reentry and keep the handle stopped on any such failure.
  class Change {
   public:
    explicit Change(bool& running) : running_(running) { running_ = false; }
    ~Change() { running_ = std::uncaught_exceptions() == exceptions_; }

   private:
    bool& running_;
    const int exceptions_ = std::uncaught_exceptions();
  };

  void CheckRunning() const {
    if (!running_) {
      throw Stopped();
    }
  }

  Slot NextSlot() const {
    CheckRunning();
    if (phase_ != Phase::kLeader) {
      throw std::logic_error("Prepare a ballot before submitting commands");
    }
    if (proposals_.size() == kMaxSlots) {
      throw LogFull();
    }

    // The prepare table includes our own disk. We reissued every slot
    // through its high vote. Tagged.unseen uses this empty slot to rule
    // out a marker from a previous read.
    const Slot slot = proposals_.size() + 1;
    if (disk_.accepted.contains(slot)) {
      throw std::logic_error("Paxos slot already occupied");
    }
    return slot;
  }

  void Persist() { lease_.store.Save(EncodeImage(options_, disk_)); }

  void Observe(Ballot ballot) {
    if (ballot > highest_) {
      highest_ = ballot;
      phase_ = Phase::kFollower;
      ballot_ = 0;
      promises_.clear();
      proposals_.clear();
      resume_ = 1;
    }
  }

  bool Promise(Ballot ballot) {
    if (!quorumkit_paxos_prepare(disk_.promised, ballot)) {
      return false;
    }

    Observe(ballot);
    disk_.promised = ballot;
    Persist();
    return true;
  }

  bool Accept(Slot slot, Ballot ballot, const Entry& entry) {
    const auto old = disk_.accepted.find(slot);
    const bool present = old != disk_.accepted.end();
    const auto previous = present ? old->second.ballot : 0;
    if (!quorumkit_paxos_accept(disk_.promised, previous, ballot, present && old->second.entry == entry)) {
      return false;
    }

    Observe(ballot);
    disk_.promised = ballot;
    disk_.accepted.insert_or_assign(slot, Vote{ballot, entry});
    return true;
  }

  void Collect(Step& step, Peer peer, Votes votes) {
    promises_.try_emplace(peer, std::move(votes));
    if (promises_.size() < options_.quorum.prepare_count) {
      return;
    }

    // Freeze this quorum for the ballot. A late promise cannot change
    // a proposal that has already escaped onto the network.
    phase_ = Phase::kLeader;
    Slot last = 0;
    for (const auto& [id, log] : promises_) {
      if (!log.empty()) {
        last = std::max(last, log.rbegin()->first);
      }
    }

    // Vote for the full suffix before offering a new slot. Send just
    // one window now. Retry can build the rest from these same votes.
    for (Slot slot = 1; slot <= last; ++slot) {
      const auto when = slot <= kSendWindow ? SendTime::kNow : SendTime::kOnRetry;
      Issue(step, slot, RecoverSlot(slot), when);
    }
    promises_.clear();

    if (last > kSendWindow && options_.quorum.size > 1) {
      step.more = true;
      resume_ = kSendWindow + 1;
    }

    if (last != 0) {
      Persist();
    }
  }

  Entry RecoverSlot(Slot slot) const {
    std::vector<quorumkit_paxos_promise> replies;
    for (const auto& [peer, log] : promises_) {
      const auto found = log.find(slot);
      replies.push_back({peer, ballot_, found == log.end() ? 0 : found->second.ballot});
    }

    uint64_t source;
    if (!quorumkit_paxos_select(options_.quorum, ballot_, replies.data(), replies.size(), &source)) {
      throw std::logic_error("Invalid Paxos prepare certificate");
    }
    if (source == options_.quorum.size) {
      return std::monostate{};  // A hole before a later vote. Propose a no-op.
    }
    return promises_.at(source).at(slot).entry;
  }

  void Issue(Step& step, Slot slot, const Entry& entry, SendTime when) {
    if (!Accept(slot, ballot_, entry)) {
      throw std::logic_error("The proposer lost its own ballot");
    }

    proposals_.emplace(slot, Proposal{entry});
    if (when == SendTime::kNow) {
      Broadcast(step, {Kind::kAccept, ballot_, slot, entry});
    }
    Count(step, options_.peer, slot, when);
  }

  void Count(Step& step, Peer peer, Slot slot, SendTime when) {
    const auto found = proposals_.find(slot);
    if (found == proposals_.end() || found->second.chosen) {
      return;
    }

    auto& proposal = found->second;
    proposal.accepted_by |= uint64_t{1} << peer;
    if (quorumkit_paxos_learned(options_.quorum, proposal.accepted_by)) {
      proposal.chosen = true;
      Learn(step, slot, proposal.entry);
      if (when == SendTime::kNow) {
        Broadcast(step, {Kind::kDecision, ballot_, slot, proposal.entry});
      }
    }
  }

  void Learn(Step& step, Slot slot, const Entry& value) {
    const auto [entry, added] = decisions_.emplace(slot, value);
    if (!added && entry->second != value) {
      throw std::logic_error("Conflicting Paxos decisions");
    }

    // Releasing slot 1 may unlock a whole suffix waiting behind it.
    while (decisions_.contains(delivered_ + 1)) {
      ++delivered_;
      const auto& next = decisions_.at(delivered_);
      Decision ready{delivered_, std::nullopt};
      if (const auto* command = std::get_if<std::string>(&next)) {
        ready.command = *command;
      } else if (const auto* marker = std::get_if<Marker>(&next)) {
        ready.barrier = ReadBarrier{options_.group, delivered_, marker->origin};
      }
      step.ready.push_back(std::move(ready));
    }
  }

  void Send(Step& step, Peer to, const Message& message) const {
    step.outgoing.push_back({to, EncodeMessage(options_, message)});
  }

  void Broadcast(Step& step, const Message& message) const {
    const auto packet = EncodeMessage(options_, message);
    for (Peer to = 0; to < options_.quorum.size; ++to) {
      if (to != options_.peer) {
        step.outgoing.push_back({to, packet});
      }
    }
  }

  const Options options_;
  Lease lease_;
  bool running_ = true;
  Disk disk_;

  Phase phase_ = Phase::kFollower;
  Ballot highest_ = 0;
  Ballot ballot_ = 0;
  std::map<Peer, Votes> promises_;
  std::map<Slot, Proposal> proposals_;
  Slot resume_ = 1;

  Slot delivered_ = 0;
  std::map<Slot, Entry> decisions_;
};

Driver Driver::Create(Options options, Store& store) {
  return Driver(std::make_unique<State>(std::move(options), store, State::Open::kCreate));
}

Driver Driver::Reopen(Options options, Store& store) {
  return Driver(std::make_unique<State>(std::move(options), store, State::Open::kReopen));
}

Driver::Driver(std::unique_ptr<State> state) : state_(std::move(state)) {}
Driver::Driver(Driver&&) noexcept = default;
Driver::~Driver() = default;

Status Driver::GetStatus() const { return state_->GetStatus(); }
Step Driver::Prepare() { return state_->Prepare(); }
Step Driver::Submit(std::string_view command) { return state_->Submit(command); }
Step Driver::BeginReadBarrier() { return state_->BeginReadBarrier(); }
Step Driver::Receive(Peer from, std::string_view packet) { return state_->Receive(from, packet); }
Step Driver::Retry() { return state_->Retry(); }

}  // namespace quorumkit::paxos
