// Can B finish installing a snapshot while A and C keep accepting fees?
// Run real file voters on a virtual clock. Only the link to B and its
// installation take time. See Raft section 7 and Ongaro's thesis, 4.2.1.
#include <unistd.h>

#include <algorithm>
#include <cassert>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include "endpoint.hpp"

namespace quorumkit::raft::peer {
namespace {

namespace fs = std::filesystem;
constexpr size_t kMiB = 1 << 20;
constexpr TimeMs kStep = 500;
constexpr TimeMs kInstall = 30000;

// Each payment adds one. Its sequence number is also its saved result.
// A snapshot needs only the last number because the input has no gaps.
std::string Payload(uint64_t number, size_t size) {
  auto bytes = std::to_string(number);
  assert(bytes.size() < size);
  bytes.resize(size, ':');
  return bytes;
}

uint64_t Read(std::string_view bytes, size_t size) {
  assert(bytes.size() == size);
  uint64_t number;
  const auto* end = bytes.data() + bytes.size();
  auto [tail, error] = std::from_chars(bytes.data(), end, number);
  assert(error == std::errc{} && tail < end && std::all_of(tail, end, [](char c) { return c == ':'; }));
  return number;
}

struct Book {
  Endpoint voter;
  uint64_t total = 0;

  void Apply(size_t unit, std::optional<uint64_t> restored = {}) {
    for (const auto& update : voter.TakeUpdates()) {
      if (update.kind == Update::Kind::kSnapshot) {
        assert(restored && *restored >= total);
        total = *restored;
        restored.reset();
      } else {
        assert(Read(update.data, unit) == total + 1);
        ++total;
      }
    }
    assert(!restored);
  }

  ReplicaView View() {
    ReplicaView view;
    assert(!voter.driver().GetView(view));
    return view;
  }
};

DriverOptions Timing() {
  DriverOptions timing;
  timing.election_timeout_ms = 45000;
  timing.election_jitter_ms = 0;
  timing.heartbeat_ms = kStep;
  timing.voter_catchup_timeout_ms = 120000;
  timing.max_entries_per_append = 10;
  timing.write_during_catchup = true;
  return timing;
}

enum class RunKind { kOverload, kBurst, kLostReply, kHealed };

struct Delivery {
  Call call;
  TimeMs due;
};

// A and C are a majority before, during and after promotion. Their link
// is prompt. A keeps one call to B in flight, including the reply wait.
class Crossing {
 public:
  Crossing(const fs::path& root, size_t unit, RunKind kind)
      : unit_(unit),
        kind_(kind),
        a_{{{"fees", "a", {{"a", "c"}, {}}}, Timing(), root / "a", true, "fees/1", 0}},
        b_{{{"fees", "b", {}}, Timing(), root / "b", true, "fees/1", 0}},
        c_{{{"fees", "c", {{"a", "c"}, {}}}, Timing(), root / "c", true, "fees/1", 0}} {
    now_ = a_.voter.driver().NextDeadline().value();
    Tick();
    assert(a_.View().leader_ready);
    term_ = a_.View().term;
    Write(1);
    assert(!a_.voter.SaveSnapshot(now_, Payload(1, ImageSize())));

    // Ask the current voters before adding B. The first probe finds
    // an empty disk. Start the measured interval at the first offer.
    MembershipRead read;
    MembershipView current;
    assert(!a_.voter.driver().BeginMembershipRead(now_, term_, read));
    Send();
    assert(!a_.voter.driver().CheckMembershipRead(read, current));
    assert(!a_.voter.driver().ChangeVoters(now_, current, {"a", "b", "c"}));
    Send();
    now_ += kStep;
    Tick();
    assert(pending_ && pending_->call.kind == RequestKind::kSnapshot);
    start_ = now_;
  }

  void Run() {
    for (unsigned half = 1; half <= 230; ++half) {
      Round(half);
      if (half == 60 || half == 80) CheckLag(half);

      if (kind_ == RunKind::kOverload && half == 120) {
        // Each replacement overtook the preceding transfer. Stop the
        // experiment with a third image in flight and account for it.
        assert(offers_ == 3 && activated_ == 2 && pending_);
        assert(pending_->call.kind == RequestKind::kSnapshot);
        assert(a_.View().changing_voters && a_.total > b_.total);
        Cancel();
        Report();
        return;
      }

      if (!a_.View().changing_voters) {
        assert(a_.View().voters.peers.size() == 3);
        const unsigned lost = kind_ == RunKind::kLostReply ? 1 : 0;
        assert(offers_ == 1 + lost && activated_ == 1 && held_ > 0);
        assert(b_.voter.Installs().covered == lost && b_.total == issued_);
        assert(b_.voter.Installs().offers == offers_ && b_.voter.Installs().ready == activated_);
        Report();
        Reopen();
        TwoMoreCuts();
        return;
      }
    }
    assert(false && "learner did not catch up");
  }

 private:
  size_t ImageSize() const { return 60 * unit_; }

  // At a tie process the saved reply, then the next batch, then the
  // local cut. The writer rechecks the actual suffix on every visit.
  void Round(unsigned half) {
    Advance();
    if (half == 80 && kind_ == RunKind::kHealed) rate_ = 20;

    // Once the joint entry has been written, both list changes run
    // alone. A final list on disk can still need its quorum.
    const auto view = a_.View();
    const bool copying =
        view.changing_voters && view.voters.old_peers.empty() && view.configuration_index <= view.committed;
    const bool burst = kind_ == RunKind::kBurst || kind_ == RunKind::kLostReply;
    if (copying && half % 2 == 0 && (!burst || half <= 40)) {
      Write(10);
    } else {
      Tick();
    }

    if (half % 40 == 0) due_ = true;
    if (due_) Cut();
  }

  void CheckLag(unsigned half) {
    assert(a_.View().changing_voters && a_.View().voters.peers.size() == 2);
    const bool continuous = kind_ == RunKind::kOverload || kind_ == RunKind::kHealed;
    const auto lag = a_.total - b_.total;
    if (half == 60) {
      assert(lag == (continuous ? 300 : 200));
      first_lag_ = lag;
    } else {
      // The observer has both application counters. Its warning does
      // not change the link schedule, the voter lists or the cut.
      assert((lag > first_lag_) == continuous);
      if (lag > first_lag_) std::cout << "warning: B fell another " << lag - first_lag_ << " fees behind\n";
      if (kind_ == RunKind::kHealed) assert(lag == 350);
      if (kind_ == RunKind::kOverload) assert(lag == 400);
    }
    Report();
  }

  void Advance() {
    now_ += kStep;
    if (pending_ && pending_->due == now_) Deliver();
  }

  void Cancel() {
    if (!pending_) return;
    assert(!a_.voter.Complete(now_, "b", pending_->call.id, {}));
    abandoned_ += pending_->call.packet.size();
    pending_.reset();
  }

  void Tick() {
    assert(!a_.voter.driver().Tick(now_));
    Send();
  }

  void Write(size_t count) {
    std::vector<std::string> data;
    data.reserve(count);
    std::vector<Driver::Proposal> fees;
    for (size_t i = 1; i <= count; ++i) {
      fees.push_back({term_, data.emplace_back(Payload(issued_ + i, unit_))});
    }
    if (auto error = a_.voter.driver().SubmitBatch(now_, fees, last_)) {
      const auto view = a_.View();
      std::fprintf(stderr, "write at %llu ms: %s, committed=%llu config=%llu\n",
                   static_cast<unsigned long long>(now_ - start_), error.message().c_str(),
                   static_cast<unsigned long long>(view.committed),
                   static_cast<unsigned long long>(view.configuration_index));
      std::abort();
    }
    issued_ += count;
    Send();
    assert(a_.total == issued_ && a_.View().term == term_);
  }

  void Send() {
    for (;;) {
      a_.Apply(unit_);
      auto calls = a_.voter.TakeRequests();
      if (calls.empty()) return;
      for (auto& call : calls) {
        if (call.peer == "c") {
          assert(call.kind != RequestKind::kSnapshot);
          auto reply = c_.voter.Receive(now_, "a", call.packet);
          c_.Apply(unit_);
          assert(!a_.voter.Complete(now_, "c", call.id, reply));
        } else {
          assert(call.peer == "b" && !pending_);
          Queue(std::move(call));
        }
      }
    }
  }

  void Queue(Call call) {
    if (!offers_ && call.kind == RequestKind::kAppend) {
      auto reply = b_.voter.Receive(now_, "a", call.packet);
      assert(!a_.voter.Complete(now_, "b", call.id, reply));
      return;
    }

    // Charge payload time in half seconds. Headers fit below one unit.
    // Keep total packet bytes separately. A 60 MiB image takes 12 s
    // at 5 MiB/s, then 18 s for staging and activation.
    const auto bytes = call.packet.size();
    const auto units = bytes / unit_;
    TimeMs delay;
    if (call.kind == RequestKind::kSnapshot) {
      assert(units == 60 && bytes < ImageSize() + 4096);
      ++offers_;
      delay = kInstall;
    } else {
      assert(call.kind == RequestKind::kAppend && units <= 10);
      delay = kStep * std::max<size_t>(1, (2 * units + rate_ - 1) / rate_);
    }
    sent_ += bytes;
    peak_ = std::max(peak_, bytes);
    pending_.emplace(Delivery{std::move(call), now_ + delay});
  }

  void Deliver() {
    auto call = std::move(pending_->call);
    pending_.reset();
    auto reply = b_.voter.Receive(now_, "a", call.packet);
    if (const auto* candidate = b_.voter.Pending()) {
      assert(call.kind == RequestKind::kSnapshot && reply.empty());
      const auto total = Read(candidate->State(), ImageSize());
      reply = b_.voter.Prepared(now_, candidate->ticket);
      b_.Apply(unit_, total);
      ++activated_;
      // Lose the reply after the host has activated the first image.
      // A second offer must find the same cut already covered.
      if (kind_ == RunKind::kLostReply && activated_ == 1) reply.clear();
    } else {
      b_.Apply(unit_);
    }
    assert(!a_.voter.Complete(now_, "b", call.id, reply));
    Send();
  }

  void Cut() {
    CaptureRequest request{{.max_log_entries = 1},
                           SnapshotCheck::kRoutine,
                           {ImageSize(), 3 * ImageSize(), 10 * unit_, 4096},
                           0,
                           now_ + 1000,
                           1ULL << 30};
    if (kind_ != RunKind::kOverload) request.grace = {80000, 900 * unit_};
    auto result = a_.voter.ReserveCapture(pool_, now_, request);
    if (auto* wait = std::get_if<Deferred>(&result)) {
      assert(wait->reason == Deferred::Reason::kReplay && wait->retry_ms == start_ + 100000);
      ++held_;
      return;
    }
    if (auto* lease = std::get_if<CaptureLease>(&result)) {
      assert(!a_.voter.PublishCapture(now_, std::move(*lease), Payload(a_.total, ImageSize())));
    } else {
      assert(std::get<SnapshotPlan>(result).action == SnapshotPlan::Action::kUnchanged);
    }
    due_ = false;
  }

  void Report() {
    const auto lag = a_.total - b_.total;
    assert(peak_ < ImageSize() + 4096 && a_.total == issued_ && b_.total <= a_.total);
    // The file fixture uses fixed-size images and a single destination.
    // Check the independent packet counts against the sender's ledger.
    const auto traffic = a_.voter.Offers();
    assert(traffic.encoded == offers_ && traffic.bytes == offers_ * (ImageSize() + 92));
    assert(traffic.peak == peak_ && !traffic.paced && !traffic.saturated);
    assert(traffic.retries == (kind_ == RunKind::kLostReply ? 1u : 0u));
    assert(traffic.retry_bytes == traffic.retries * (ImageSize() + 92));
    assert(traffic.replies + traffic.no_reply + traffic.outstanding == offers_);
    const auto entries = a_.View().last_log.index - b_.View().applied;
    std::cout << "unit=" << unit_ << " elapsed_ms=" << now_ - start_ << " fees=" << issued_ << " behind=" << lag
              << " entries=" << entries << " offers=" << offers_ << " activated=" << activated_
              << " covered=" << b_.voter.Installs().covered << " held=" << held_ << " sent=" << sent_
              << " peak=" << peak_ << " abandoned=" << abandoned_ << '\n';
  }

  // A joined voter reopens from its own image and learns commitment
  // again. Read through the last fee before issuing any further work.
  void Reopen() {
    assert(!b_.voter.driver().CheckApplied("fees", last_));
    Cancel();
    b_.total = 0;
    b_.voter.Restart(now_);
    const auto* image = b_.voter.Pending();
    assert(image);
    const auto total = Read(image->State(), ImageSize());
    assert(b_.voter.Prepared(now_, image->ticket).empty());
    b_.Apply(unit_, total);
    ThroughLastFee();
  }

  void ThroughLastFee() {
    for (int i = 0; i < 10 && b_.total != issued_; ++i) {
      Advance();
      Tick();
    }
    assert(b_.total == issued_ && !b_.voter.driver().CheckApplied("fees", last_));
  }

  void TwoMoreCuts() {
    const auto before = offers_;
    for (int i = 0; i < 2; ++i) {
      Write(1);
      ThroughLastFee();
      Cut();
      assert(a_.View().snapshot.index == last_.index);
    }
    Cancel();
    assert(offers_ == before && a_.View().term == term_);
    std::printf("reopened fees=%llu through=%llu cuts=2\n", static_cast<unsigned long long>(issued_),
                static_cast<unsigned long long>(last_.index));
  }

  const size_t unit_;
  const RunKind kind_;
  const CapturePool pool_{{1, 512 * kMiB, 68 * kMiB, 16 * kMiB}};
  Book a_, b_, c_;
  TimeMs now_ = 0;
  TimeMs start_ = 0;
  uint64_t term_ = 0;
  LogPosition last_{};
  uint64_t issued_ = 0;
  uint64_t first_lag_ = 0;
  size_t rate_ = 5;
  std::optional<Delivery> pending_;
  bool due_ = false;
  unsigned offers_ = 0;
  unsigned activated_ = 0;
  unsigned held_ = 0;
  size_t sent_ = 0;
  size_t peak_ = 0;
  size_t abandoned_ = 0;
};

void Run(size_t unit, RunKind kind) {
  char root[] = "/tmp/qk-ferry.XXXXXX";
  assert(mkdtemp(root));
  Crossing(root, unit, kind).Run();
  fs::remove_all(root);
}

}  // namespace
}  // namespace quorumkit::raft::peer

int main(int argc, char** argv) {
  using namespace quorumkit::raft::peer;
  if (argc != 1 && (argc != 2 || std::string_view(argv[1]) != "--full")) return 2;
  const auto unit = argc == 2 ? kMiB : 4096;
  if (unit == kMiB && fs::space("/tmp").available < 4096 * kMiB) {
    std::fprintf(stderr, "The full run needs 4 GiB free under /tmp\n");
    return 1;
  }
  for (auto kind : {RunKind::kOverload, RunKind::kBurst, RunKind::kLostReply, RunKind::kHealed}) {
    Run(unit, kind);
  }
}
