#include "quorumkit/abd/register.hpp"

#include <algorithm>
#include <map>
#include <stdexcept>
#include <utility>

#include "quorumkit/abd.h"
#include "records.hpp"

namespace quorumkit::abd {
namespace {

// Bo is waiting for A's reply when Charlie asks Bo for the sign. Which
// name should Bo send? Serve Charlie from the local disk. Keep the answer
// to Bo's own query frozen until his write-back finishes. See ABD, §4.
struct Call {
  Request request;
  std::optional<std::string> write;
  std::map<Peer, Cell> reports;
  std::optional<Cell> candidate;
  std::vector<quorumkit_abd_ack> acks;

  bool Answered(Peer peer) const {
    if (!candidate) {
      return reports.contains(peer);
    }
    return std::any_of(acks.begin(), acks.end(), [peer](const auto& ack) { return ack.peer == peer; });
  }
};

quorumkit_abd_tag Wire(Tag tag) { return {tag.counter, tag.writer}; }
quorumkit_abd_request Wire(Request request) { return {request.owner, request.sequence}; }

quorumkit_abd_configuration Majority(const Options& options) {
  const auto needed = options.size / 2 + 1;
  const quorumkit_abd_configuration group{options.size, needed, needed};
  if (!quorumkit_abd_valid(group) || options.peer >= group.size || (options.writer && *options.writer >= group.size) ||
      options.group.empty() || options.group.size() > 255 || options.encoding.empty() ||
      options.encoding.size() > 255 || options.initial.size() > kMaxValue) {
    throw std::invalid_argument("Invalid register group, peer or initial value");
  }
  return group;
}

}  // namespace

class Register::State {
 public:
  enum class Open { kCreate, kReopen };

  State(Options options, Store& store, Open mode)
      : options_(std::move(options)), group_(Majority(options_)), lease_(store) {
    const auto image = store.Load();
    if (mode == Open::kCreate) {
      if (image) {
        throw std::logic_error("Register store already exists");
      }
      disk_.cell.value = options_.initial;
      Persist();
    } else {
      if (!image) {
        throw std::runtime_error("Missing register store");
      }
      disk_ = Recover(options_, *image);
    }
  }

  Step Begin(std::optional<std::string> value) {
    CheckRunning();
    if (pending_) {
      throw std::logic_error("A register call is already pending");
    }
    if (value && options_.writer && options_.peer != *options_.writer) {
      throw std::logic_error("Only the designated writer can change this sign");
    }
    if (value && value->size() > kMaxValue) {
      throw std::length_error("Register value too large");
    }
    if (disk_.sequence == INT64_MAX || disk_.generation == INT64_MAX) {
      throw std::overflow_error("Register store exhausted");
    }

    if (value && disk_.cell.tag.counter == INT64_MAX) {
      throw std::overflow_error("Register writer exhausted");
    }

    return Event([&](Step& step) {
      step.started = Request{options_.peer, ++disk_.sequence};
      dirty_ = true;
      pending_ = Call{*step.started, std::move(value), {}, {}, {}};

      if (pending_->write && options_.writer) {
        Write(step, {});
      } else {
        Report(step, options_.peer, disk_.cell);
        SendMissing(step);
      }
    });
  }

  Step Receive(Peer from, std::string_view bytes) {
    CheckRunning();
    auto message = Decode(options_, from, bytes);
    if (!message) {
      return {};
    }

    return Event([&](Step& step) {
      const auto request = message->request;
      switch (message->kind) {
        case Kind::kQuery:
          Send(step, from, {Kind::kReport, request, disk_.cell});
          break;
        case Kind::kCopy:
          Install(message->cell);
          Send(step, from, {Kind::kAck, request, {message->cell.tag, {}}, disk_.cell.tag});
          break;
        case Kind::kReport:
          if (pending_ && request == pending_->request && !pending_->candidate) {
            Report(step, from, std::move(message->cell));
          }
          break;
        case Kind::kAck:
          if (pending_ && request == pending_->request && pending_->candidate &&
              message->cell.tag == pending_->candidate->tag) {
            Acknowledge(step, from, message->saved);
          }
          break;
      }
    });
  }

  Step Retry() {
    CheckRunning();
    Step step;
    SendMissing(step);
    return step;
  }

  Status GetStatus() const {
    CheckRunning();
    if (!pending_) {
      return {disk_.cell.tag, Phase::kIdle, std::nullopt};
    }
    return {disk_.cell.tag, pending_->candidate ? Phase::kCopy : Phase::kQuery, pending_->request};
  }

 private:
  struct Lease {
    explicit Lease(Store& store) : store(store) {
      if (store.open_.test_and_set()) {
        throw std::logic_error("Register store already open");
      }
    }
    ~Lease() { store.open_.clear(); }
    Store& store;
  };

  void CheckRunning() const {
    if (!running_) {
      throw std::logic_error("Register is saving or stopped");
    }
  }

  // A single image covers the sequence reservation, the writer's counter
  // and any local copy. A failed save strands every effect in this frame.
  template <class Action>
  Step Event(Action action) {
    running_ = false;
    Step step;
    action(step);
    if (dirty_) {
      Persist();
    }
    running_ = true;
    return step;
  }

  void Persist() {
    if (disk_.generation == INT64_MAX) {
      throw std::overflow_error("Register store exhausted");
    }
    ++disk_.generation;
    lease_.store.Save(Encode(options_, disk_));
    dirty_ = false;
  }

  void CheckReservation(Tag tag) const {
    if (tag.writer == options_.peer && tag.counter > disk_.reserved) {
      throw std::runtime_error("Register writer lost a reservation");
    }
  }

  void Install(const Cell& incoming) {
    CheckReservation(incoming.tag);
    bool replace;
    if (quorumkit_abd_install(group_, Wire(disk_.cell.tag), Wire(incoming.tag), disk_.cell.value == incoming.value,
                              &replace) != QUORUMKIT_ABD_OK) {
      throw std::runtime_error("Conflicting register values");
    }
    if (replace) {
      disk_.cell = incoming;
      dirty_ = true;
    }
  }

  void Report(Step& step, Peer from, Cell cell) {
    CheckReservation(cell.tag);
    auto& call = *pending_;
    for (const auto& [peer, report] : call.reports) {
      if (report.tag == cell.tag && report.value != cell.value) {
        throw std::runtime_error("Conflicting query replies");
      }
    }
    call.reports.try_emplace(from, std::move(cell));
    if (call.reports.size() < group_.query_count) {
      return;
    }

    std::vector<quorumkit_abd_report> answers;
    for (const auto& [peer, report] : call.reports) {
      answers.push_back({peer, Wire(call.request), Wire(report.tag)});
    }
    Peer source;
    if (quorumkit_abd_select(group_, Wire(call.request), answers.data(), answers.size(), &source) != QUORUMKIT_ABD_OK) {
      throw std::logic_error("Invalid register query quorum");
    }

    auto& best = call.reports.at(source);
    if (call.write) {
      Write(step, best.tag);
    } else {
      Copy(step, std::move(best));
    }
  }

  // Ada and Bo can both see seven. The writer number orders their two
  // eights. Keep the local reservation even if another write has already
  // reached this disk. See Lynch and Shvartsman, section 4.1.
  void Write(Step& step, Tag observed) {
    quorumkit_abd_tag next{};
    if (quorumkit_abd_successor(group_, options_.peer, disk_.reserved, Wire(observed), &next) != QUORUMKIT_ABD_OK) {
      throw std::overflow_error("Register writer exhausted");
    }

    disk_.reserved = next.counter;
    dirty_ = true;
    Copy(step, {{next.counter, next.writer}, std::move(*pending_->write)});
  }

  void Copy(Step& step, Cell candidate) {
    pending_->reports.clear();
    pending_->candidate = std::move(candidate);
    Install(*pending_->candidate);
    Acknowledge(step, options_.peer, disk_.cell.tag);
    SendMissing(step);
  }

  void Acknowledge(Step& step, Peer from, Tag saved) {
    CheckReservation(saved);
    auto& call = *pending_;
    if (call.Answered(from)) {
      return;
    }
    const auto tag = call.candidate->tag;
    auto& acks = call.acks;
    acks.push_back({from, Wire(call.request), Wire(tag), Wire(saved)});
    const auto status = quorumkit_abd_acknowledged(group_, Wire(call.request), Wire(tag), acks.data(), acks.size());
    if (status == QUORUMKIT_ABD_INVALID) {
      acks.pop_back();
      return;
    }
    if (status != QUORUMKIT_ABD_OK) {
      return;
    }

    if (call.write) {
      step.completed = WriteReceipt{call.request, tag};
    } else {
      step.completed = ReadResult{call.request, tag, std::move(call.candidate->value)};
    }
    pending_.reset();
  }

  void Send(Step& step, Peer to, const Message& message) const {
    step.outgoing.push_back({to, Encode(options_, message)});
  }

  void SendMissing(Step& step) const {
    if (!pending_) {
      return;
    }
    const auto& call = *pending_;
    const auto packet = call.candidate ? Encode(options_, {Kind::kCopy, call.request, *call.candidate})
                                       : Encode(options_, {Kind::kQuery, call.request});
    for (Peer peer = 0; peer < group_.size; ++peer) {
      if (!call.Answered(peer)) {
        step.outgoing.push_back({peer, packet});
      }
    }
  }

  const Options options_;
  const quorumkit_abd_configuration group_;
  Lease lease_;
  Disk disk_;
  std::optional<Call> pending_;
  bool running_ = true;
  bool dirty_ = false;
};

Register::Register(std::unique_ptr<State> state) : state_(std::move(state)) {}
Register::~Register() = default;
Register::Register(Register&&) noexcept = default;

Register Register::Create(Options options, Store& store) {
  return Register(std::make_unique<State>(std::move(options), store, State::Open::kCreate));
}

Register Register::Reopen(Options options, Store& store) {
  return Register(std::make_unique<State>(std::move(options), store, State::Open::kReopen));
}

Step Register::BeginRead() { return state_->Begin(std::nullopt); }
Step Register::BeginWrite(std::string value) { return state_->Begin(std::move(value)); }
Step Register::Receive(Peer sender, std::string_view bytes) { return state_->Receive(sender, bytes); }
Step Register::Retry() { return state_->Retry(); }
Status Register::GetStatus() const { return state_->GetStatus(); }

}  // namespace quorumkit::abd
