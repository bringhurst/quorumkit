#include "quorumkit/paxos/driver.hpp"

#include <algorithm>
#include <bit>
#include <map>
#include <stdexcept>
#include <utility>

#include "host.hpp"
#include "pages.hpp"
#include "records.hpp"
#include "transfer.hpp"

namespace quorumkit::paxos {
namespace {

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

    if (options_.checkpoint_format && (Format().empty() || Format().size() > kMaxFormatBytes)) {
      throw std::invalid_argument("Invalid Paxos checkpoint format");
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
    if (Format().empty()) {
      disk_ = Recover(options_, *image);
    } else {
      auto saved = RecoverGeneration(options_, Format(), *image);
      generation_ = saved.number;
      checkpoint_ = std::move(saved.checkpoint);
      disk_ = std::move(saved.suffix);
      delivered_ = checkpoint_.cut;
    }
    highest_ = disk_.promised;
  }

  Status GetStatus() const {
    CheckRunning();
    return {phase_, ballot_, disk_.promised, delivered_, checkpoint_.cut};
  }

  std::optional<Checkpoint> GetCheckpoint() const {
    CheckRunning();
    if (checkpoint_.cut == 0) {
      return std::nullopt;
    }
    return checkpoint_;
  }

  void SaveCheckpoint(Checkpoint checkpoint) {
    CheckRunning();
    if (Format().empty() || checkpoint.cut <= checkpoint_.cut || checkpoint.cut > delivered_ ||
        checkpoint.state.size() > kMaxStateBytes) {
      throw std::invalid_argument("Expected a new checkpoint through an applied slot");
    }

    Change change(running_);
    Install(std::move(checkpoint));
  }

  Step Prepare() {
    CheckRunning();
    const auto next = NextBallot(options_.peer, options_.quorum.size, highest_);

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
    Collect(step, options_.peer, {Kind::kPromise, next, 0, {}, disk_.accepted});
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
    auto incoming = DecodeMessage(options_, peer, bytes, Format());
    if (!incoming) {
      return pin_ || download_ ? ReceiveTransfer(peer, bytes) : Step{};
    }

    Change change(running_);
    auto& message = *incoming;
    Step step;
    switch (message.kind) {
      case Kind::kPrepare:
        if (Promise(message.ballot)) {
          Report(step, peer, message.ballot);
        } else {
          Send(step, peer, {Kind::kPreempted, disk_.promised});
        }
        break;
      case Kind::kMissing:
        if (phase_ == Phase::kLeader) {
          Repair(step, peer, message.slot, message.last);
        }
        break;
      case Kind::kOffer:
        if (phase_ == Phase::kFollower && source_ == peer && message.copy->cut > delivered_) {
          Observe(message.ballot);
          source_.reset();
          download_.emplace(*message.copy);
          RequestPage(step);
        }
        break;
      case Kind::kFetchVotes:
        if (pages_) {
          if (auto page = pages_->Read(message.ballot, message.slot)) {
            Send(step, peer, *page);
          }
        }
        break;
      case Kind::kVotePage:
      case Kind::kPromise:
        if (phase_ == Phase::kPreparing && message.ballot == ballot_ && !download_) {
          Collect(step, peer, std::move(message));
        }
        break;
      case Kind::kAccept: {
        const auto result = Accept(message.slot, message.ballot, message.entry);
        if (result == Acceptance::kNew) {
          Persist();
        }

        if (result != Acceptance::kRejected) {
          Send(step, peer, {Kind::kAccepted, message.ballot, message.slot});
        } else if (disk_.promised > message.ballot) {
          Send(step, peer, {Kind::kPreempted, disk_.promised});
        }
        break;
      }
      case Kind::kAccepted:
        if (phase_ == Phase::kLeader && message.ballot == ballot_) {
          Count(step, peer, message.slot, SendTime::kNow);
        }
        break;
      case Kind::kDecision:
        // A delayed decision still counts after a change of leader.
        Observe(message.ballot);
        Learn(step, message.slot, message.entry);
        if (message.slot <= LastOpenSlot(checkpoint_.cut)) {
          Send(step, peer, {Kind::kReceived, message.ballot, message.slot});
        }
        break;
      case Kind::kReceived:
        if (phase_ == Phase::kLeader && message.ballot == ballot_) {
          Received(peer, message.slot);
        }
        break;
      case Kind::kPreempted:
        Observe(message.ballot);
        break;
    }
    return step;
  }

  Step CatchUp(Peer source) {
    CheckRunning();
    if (source >= options_.quorum.size || source == options_.peer) {
      throw std::invalid_argument("Expected another Paxos peer");
    }
    if (phase_ != Phase::kFollower) {
      throw std::logic_error("Only a follower can ask for decisions");
    }

    // C has slots one and four. Ask for two and three. Slot four can
    // run as soon as the last missing decision arrives.
    const Slot limit = Format().empty() ? kMaxSlots : kLastSlot;
    if (delivered_ == limit) {
      return {};
    }
    if (delivered_ == LastOpenSlot(checkpoint_.cut)) {
      throw LogFull();
    }

    Slot last = std::min(delivered_ + kSendWindow, LastOpenSlot(checkpoint_.cut));
    const auto next = decisions_.upper_bound(delivered_);
    if (next != decisions_.end()) {
      last = std::min(last, next->first - 1);
    }

    Step step;
    Message request{Kind::kMissing, 0, delivered_ + 1};
    request.last = last;
    Send(step, source, request);
    download_.reset();
    source_ = source;
    return step;
  }

  Step Retry() {
    CheckRunning();
    if (download_) {
      Step step;
      RequestPage(step);
      return step;
    }

    if (phase_ == Phase::kPreparing) {
      if (promises_.size() == options_.quorum.prepare_count) {
        Step step;
        for (const auto& [peer, row] : promises_) {
          if (row.More()) {
            Send(step, peer, {Kind::kFetchVotes, ballot_, row.votes.rbegin()->first});
          }
        }
        return step;
      }

      // The original promise might have been lost. A new ballot gets a
      // fresh disk image from every peer that answers.
      return Prepare();
    }

    Step step;
    SendMissing(step);
    return step;
  }

 private:
  enum class SendTime { kNow, kOnRetry };

  void CheckRunning() const {
    if (!running_) {
      throw Stopped();
    }
  }

  std::string_view Format() const {
    return options_.checkpoint_format ? std::string_view(*options_.checkpoint_format) : std::string_view{};
  }

  Slot NextSlot() const {
    CheckRunning();
    if (phase_ != Phase::kLeader) {
      throw std::logic_error("Prepare a ballot before submitting commands");
    }

    const Slot last = proposals_.empty() ? checkpoint_.cut : proposals_.rbegin()->first;
    if (last >= LastOpenSlot(checkpoint_.cut)) {
      throw LogFull();
    }

    // The prepare table includes our own disk. We reissued every slot
    // through its high vote. Tagged.unseen uses this empty slot to rule
    // out a marker from a previous read.
    const Slot slot = last + 1;
    if (disk_.accepted.contains(slot)) {
      throw std::logic_error("Paxos slot already occupied");
    }
    return slot;
  }

  void Persist() {
    if (Format().empty()) {
      lease_.store.Save(EncodeImage(options_, disk_));
    } else {
      Publish(checkpoint_);
    }
  }

  void Publish(const Checkpoint& copy) {
    if (generation_ == UINT64_MAX) {
      throw std::overflow_error("Paxos disk generations exhausted");
    }
    lease_.store.Save(EncodeGeneration(options_, Format(), generation_ + 1, copy, disk_));
    ++generation_;
  }

  // C can vote while the host copies its till. Use C's current disk
  // at publication. Erase the old votes only after Save.
  void Install(Checkpoint copy) {
    Publish(copy);
    checkpoint_ = std::move(copy);
    const Slot cut = checkpoint_.cut;
    disk_.accepted.erase(disk_.accepted.begin(), disk_.accepted.upper_bound(cut));
    decisions_.erase(decisions_.begin(), decisions_.upper_bound(cut));
    proposals_.erase(proposals_.begin(), proposals_.upper_bound(cut));
    missing_.erase(missing_.begin(), missing_.upper_bound(cut));
  }

  void Observe(Ballot ballot) {
    if (ballot > highest_) {
      highest_ = ballot;
      phase_ = Phase::kFollower;
      ballot_ = 0;
      promises_.clear();
      pages_.reset();
      source_.reset();
      download_.reset();
      pin_.reset();
      proposals_.clear();
      missing_.clear();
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

  void Report(Step& step, Peer peer, Ballot ballot) {
    std::optional<CopyId> copy;
    if (checkpoint_.cut != 0) {
      pin_.emplace(options_.peer, ballot, generation_, checkpoint_);
      copy = pin_->Id();
    }

    if (Format().empty() || disk_.accepted.size() <= kSendWindow) {
      Send(step, peer, {Kind::kPromise, ballot, 0, {}, disk_.accepted, copy});
      return;
    }

    pages_.emplace(ballot, disk_.accepted, copy);
    Send(step, peer, pages_->Read(ballot, 0).value());
  }

  // A cashier who missed more than a window needs a newer checkpoint
  // before it can vote or hold a decision that far ahead.
  bool OpenSlot(Slot slot) const { return checkpoint_.cut < slot && slot <= LastOpenSlot(checkpoint_.cut); }

  enum class Acceptance { kRejected, kRepeat, kNew };

  Acceptance Accept(Slot slot, Ballot ballot, const Entry& entry) {
    if (!OpenSlot(slot)) {
      return Acceptance::kRejected;
    }

    const auto old = disk_.accepted.find(slot);
    const bool present = old != disk_.accepted.end();
    const auto previous = present ? old->second.ballot : 0;
    if (!quorumkit_paxos_accept(disk_.promised, previous, ballot, present && old->second.entry == entry)) {
      return Acceptance::kRejected;
    }

    // B saved Steve and lost the reply. The rule checked the current
    // promise and the whole entry. The earlier save still covers B's vote.
    if (previous == ballot) {
      return Acceptance::kRepeat;
    }

    Observe(ballot);
    disk_.promised = ballot;
    disk_.accepted.insert_or_assign(slot, Vote{ballot, entry});

    // The owner can only send accepts after fetching its whole quorum.
    pages_.reset();
    return Acceptance::kNew;
  }

  void Collect(Step& step, Peer peer, Message message) {
    // The first page reserves a row in this quorum. A later voter
    // cannot fill in for a missing page or change the reported cut.
    const auto count = options_.quorum.prepare_count;
    if (message.slot == 0) {
      if (promises_.size() == count || promises_.contains(peer)) {
        return;
      }
      promises_.emplace(peer, Row{std::move(message.votes), message.copy, message.last});
    } else if (!promises_.contains(peer) || !promises_.at(peer).Append(std::move(message))) {
      return;
    }

    const auto& received = promises_.at(peer);
    if (received.More()) {
      Send(step, peer, {Kind::kFetchVotes, ballot_, received.votes.rbegin()->first});
      return;
    }
    if (promises_.size() < count) {
      return;
    }

    // Compact.select requires a local checkpoint through every
    // reported cut before the first new vote.
    std::optional<CopyId> greatest;
    for (const auto& [sender, row] : promises_) {
      if (row.More()) {
        return;
      }
      if (row.copy && (!greatest || row.copy->cut > greatest->cut)) {
        greatest = row.copy;
      }
    }
    if (greatest && greatest->cut > checkpoint_.cut) {
      download_.emplace(*greatest);
      RequestPage(step);
      return;
    }
    Lead(step);
  }

  // A learner needs decisions. Sending the local votes here could
  // turn an unchosen sale into a receipt. Stop at the first open slot.
  void Repair(Step& step, Peer learner, Slot first, Slot last) {
    if (first <= checkpoint_.cut) {
      // Share one pin across learners. Keep serving it through later
      // saves until somebody asks for a slot beyond the pinned cut.
      if (!pin_ || pin_->Id().cut < first) {
        pin_.emplace(options_.peer, ballot_, generation_, checkpoint_);
      }
      Send(step, learner, {Kind::kOffer, ballot_, 0, {}, {}, pin_->Id()});
      return;
    }

    for (auto it = proposals_.lower_bound(first); it != proposals_.end() && it->first <= last; ++it) {
      if (!it->second.chosen) {
        break;
      }
      Send(step, learner, {Kind::kDecision, ballot_, it->first, it->second.entry});
    }
  }

  void RequestPage(Step& step) const {
    const auto request = download_->Next().value();
    step.outgoing.push_back({request.copy.source, EncodeTransfer(options_, Format(), request)});
  }

  Step ReceiveTransfer(Peer peer, std::string_view bytes) {
    auto packet = DecodeTransfer(options_, Format(), peer, bytes);
    if (!packet) {
      return {};
    }

    Step step;
    if (const auto* request = std::get_if<Fetch>(&*packet)) {
      if (!pin_) {
        return step;
      }
      if (auto page = pin_->Read(*request)) {
        step.outgoing.push_back({peer, EncodeTransfer(options_, Format(), std::move(*page))});
      }
      return step;
    }

    const auto& page = std::get<Chunk>(*packet);
    if (!download_ || download_->Next() != page.request) {
      return step;
    }

    Change change(running_);
    auto copy = download_->Receive(page);
    if (!copy) {
      RequestPage(step);
      return step;
    }

    // Late decisions can advance our own till during the download. Only
    // ask the host to restore a state ahead of its current position.
    download_.reset();
    if (copy->cut > checkpoint_.cut) {
      Install(std::move(*copy));
      if (checkpoint_.cut > delivered_) {
        step.restored = checkpoint_;
        delivered_ = checkpoint_.cut;
        Release(step);
      }
    }

    // Only a frozen prepare quorum can turn this peer into a leader.
    if (phase_ == Phase::kPreparing) {
      Lead(step);
    }
    return step;
  }

  void Lead(Step& step) {
    phase_ = Phase::kLeader;
    const Slot cut = checkpoint_.cut;
    Slot last = cut;
    for (const auto& [id, row] : promises_) {
      if (!row.votes.empty()) {
        last = std::max(last, row.votes.rbegin()->first);
      }
    }

    // Vote for the full suffix before offering a new slot. Charge the
    // first window against the same byte and slot limits as a retry.
    for (Slot slot = cut + 1; slot <= last; ++slot) {
      Issue(step, slot, RecoverSlot(slot), SendTime::kOnRetry);
    }
    promises_.clear();

    if (last != cut) {
      Persist();
      SendMissing(step);
    }
  }

  Entry RecoverSlot(Slot slot) const {
    std::vector<quorumkit_paxos_promise> replies;
    for (const auto& [peer, row] : promises_) {
      const auto found = row.votes.find(slot);
      replies.push_back({peer, ballot_, found == row.votes.end() ? 0 : found->second.ballot});
    }

    uint64_t source;
    if (!quorumkit_paxos_select(options_.quorum, ballot_, replies.data(), replies.size(), &source)) {
      throw std::logic_error("Invalid Paxos prepare certificate");
    }
    if (source == options_.quorum.size) {
      return std::monostate{};  // A hole before a later vote. Propose a no-op.
    }
    return promises_.at(source).votes.at(slot).entry;
  }

  void Issue(Step& step, Slot slot, const Entry& entry, SendTime when) {
    if (Accept(slot, ballot_, entry) != Acceptance::kNew) {
      throw std::logic_error("The proposer lost its own ballot");
    }

    proposals_.emplace(slot, Proposal{entry});
    if (options_.quorum.size > 1) {
      missing_.emplace(slot, Others());
    }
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
    if (!quorumkit_paxos_learned(options_.quorum, proposal.accepted_by)) {
      missing_.at(slot) &= ~(uint64_t{1} << peer);
      return;
    }

    // Even a voter that answered needs the decision. Start a new set
    // of missing replies. None of these replies counts as a vote.
    if (options_.quorum.size > 1) {
      missing_.at(slot) = Others();
    }
    proposal.chosen = true;
    Learn(step, slot, proposal.entry);
    if (when == SendTime::kNow) {
      Broadcast(step, {Kind::kDecision, ballot_, slot, proposal.entry});
    }
  }

  uint64_t Others() const {
    const auto members = UINT64_MAX >> (64 - options_.quorum.size);
    return members & ~(uint64_t{1} << options_.peer);
  }

  // C can hold slot four while waiting for slot two. Acknowledge each
  // slot separately. A restart loses this knowledge. CatchUp asks again.
  void Received(Peer peer, Slot slot) {
    const auto waiting = missing_.find(slot);
    if (waiting == missing_.end() || !proposals_.at(slot).chosen) {
      return;
    }

    waiting->second &= ~(uint64_t{1} << peer);
    if (waiting->second == 0) {
      missing_.erase(waiting);
    }
  }

  void SendMissing(Step& step) {
    size_t remaining = kRetryBytes;
    auto current = missing_.lower_bound(resume_);
    for (Slot sent = 0; current != missing_.end() && sent < kSendWindow; ++sent, ++current) {
      const auto [slot, peers] = *current;
      const auto& proposal = proposals_.at(slot);
      const auto kind = proposal.chosen ? Kind::kDecision : Kind::kAccept;
      const auto packet = EncodeMessage(options_, {kind, ballot_, slot, proposal.entry}, Format());
      const auto bytes = packet.size() * std::popcount(peers);
      if (bytes > remaining) {
        break;
      }

      remaining -= bytes;
      for (Peer to = 0; to < options_.quorum.size; ++to) {
        if (peers & (uint64_t{1} << to)) {
          step.outgoing.push_back({to, packet});
        }
      }
    }

    step.more = current != missing_.end();
    resume_ = step.more ? current->first : 1;
  }

  void Learn(Step& step, Slot slot, const Entry& value) {
    if (!OpenSlot(slot)) {
      return;
    }

    const auto [entry, added] = decisions_.emplace(slot, value);
    if (!added && entry->second != value) {
      throw std::logic_error("Conflicting Paxos decisions");
    }

    Release(step);
  }

  void Release(Step& step) {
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
    step.outgoing.push_back({to, EncodeMessage(options_, message, Format())});
  }

  void Broadcast(Step& step, const Message& message) const {
    const auto packet = EncodeMessage(options_, message, Format());
    for (Peer to = 0; to < options_.quorum.size; ++to) {
      if (to != options_.peer) {
        step.outgoing.push_back({to, packet});
      }
    }
  }

  const Options options_;
  StoreLease lease_;
  bool running_ = true;
  Disk disk_;
  uint64_t generation_ = 0;
  Checkpoint checkpoint_;
  std::optional<Pinned> pin_;
  std::optional<PinnedVotes> pages_;

  Phase phase_ = Phase::kFollower;
  Ballot highest_ = 0;
  Ballot ballot_ = 0;
  std::map<Peer, Row> promises_;
  std::optional<Peer> source_;  // Follower waiting for a checkpoint offer.
  std::optional<Download> download_;
  std::map<Slot, Proposal> proposals_;
  std::map<Slot, uint64_t> missing_;  // Peers still missing each accept or decision.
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
std::optional<Checkpoint> Driver::GetCheckpoint() const { return state_->GetCheckpoint(); }
void Driver::SaveCheckpoint(Checkpoint checkpoint) { state_->SaveCheckpoint(std::move(checkpoint)); }
Step Driver::Prepare() { return state_->Prepare(); }
Step Driver::Submit(std::string_view command) { return state_->Submit(command); }
Step Driver::BeginReadBarrier() { return state_->BeginReadBarrier(); }
Step Driver::Receive(Peer from, std::string_view packet) { return state_->Receive(from, packet); }
Step Driver::CatchUp(Peer source) { return state_->CatchUp(source); }
Step Driver::Retry() { return state_->Retry(); }

}  // namespace quorumkit::paxos
