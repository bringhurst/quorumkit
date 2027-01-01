// A offered the same book to B and D. C wins the next election before
// D sees its packet. Which image can D install? See Raft sections 6 and 7.
#include <unistd.h>

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "endpoint.hpp"

namespace quorumkit::raft::peer {
namespace {

namespace fs = std::filesystem;

DriverOptions Timing() {
  DriverOptions timing;
  timing.election_timeout_ms = 100;
  timing.election_jitter_ms = 0;
  timing.heartbeat_ms = 10;
  timing.write_during_catchup = true;
  return timing;
}

// Apply each fee once. Loading an image replaces the old total before
// the sender can hear the install reply.
struct Desk {
  Endpoint voter;
  unsigned total = 0;

  ReplicaView View() {
    ReplicaView view;
    assert(!voter.driver().GetView(view));
    return view;
  }

  void Apply(std::optional<unsigned> image = {}) {
    for (const auto& update : voter.TakeUpdates()) {
      if (update.kind == Update::Kind::kSnapshot) {
        total = image.value();
        image.reset();
      } else {
        total += std::stoul(update.data);
      }
    }
    assert(!image);
  }

  std::string Receive(TimeMs now, const std::string& sender, const Call& call) {
    auto reply = voter.Receive(now, sender, call.packet);
    if (auto* candidate = voter.Pending()) {
      assert(reply.empty() && call.kind == RequestKind::kSnapshot);
      const auto state = candidate->State();
      assert(state == "7" || state == "9");
      const unsigned value = state.front() - '0';
      reply = voter.Prepared(now, candidate->ticket);
      Apply(value);
    } else {
      Apply();
    }
    return reply;
  }
};

class Offices {
 public:
  explicit Offices(const fs::path& root, DriverOptions timing = Timing())
      : a{{{"fees", "a", {{"a", "c"}, {}}}, timing, root / "a", true, "fees/1", 0}},
        b{{{"fees", "b", {}}, Timing(), root / "b", true, "fees/1", 0}},
        c{{{"fees", "c", {{"a", "c"}, {}}}, Timing(), root / "c", true, "fees/1", 0}},
        d{{{"fees", "d", {}}, Timing(), root / "d", true, "fees/1", 0}} {}

  // Hold at most one snapshot. The sender has one transfer slot.
  void Send(Desk& from, TimeMs now, Call* hold = nullptr) {
    const auto& sender = from.voter.config().local_peer;
    for (;;) {
      from.Apply();
      auto calls = from.voter.TakeRequests();
      if (calls.empty()) return;
      for (auto& call : calls) {
        if (hold && call.kind == RequestKind::kSnapshot) {
          assert(hold->packet.empty());
          *hold = std::move(call);
          continue;
        }
        auto reply = routes.at(call.peer)->Receive(now, sender, call);
        assert(!from.voter.Complete(now, call.peer, call.id, reply));
      }
    }
  }

  void Charge(Desk& from, TimeMs now, const std::string& fee) {
    LogPosition position;
    assert(!from.voter.driver().Submit(now, from.View().term, fee, position));
    Send(from, now);
    assert(!from.voter.driver().CheckApplied("fees", position));
  }

  void AddLearners(Desk& from, TimeMs now, std::vector<std::string> target = {"a", "b", "c", "d"}) {
    MembershipRead read;
    MembershipView current;
    assert(!from.voter.driver().BeginMembershipRead(now, from.View().term, read));
    Send(from, now);
    assert(!from.voter.driver().CheckMembershipRead(read, current));
    assert(!from.voter.driver().ChangeVoters(now, current, std::move(target)));
    Send(from, now);
  }

  Desk a, b, c, d;

 private:
  const std::map<std::string, Desk*> routes{{"a", &a}, {"b", &b}, {"c", &c}, {"d", &d}};
};

enum class Stop { kNone, kCancel, kRestart };

// The install finished on B at 113 ms. Which replies can still start
// the joint change at A? The learner reservation expires at 122 ms.
void HeldReply(const fs::path& root, TimeMs arrival, Stop stop) {
  auto timing = Timing();
  timing.voter_catchup_timeout_ms = 20;
  Offices offices(root, timing);
  auto& a = offices.a;
  auto& b = offices.b;
  assert(!a.voter.driver().Tick(100));
  offices.Send(a, 100);
  offices.Charge(a, 101, "7");
  assert(!a.voter.SaveSnapshot(101, "7"));
  offices.AddLearners(a, 102, {"a", "b", "c"});

  Call offer{};
  assert(!a.voter.driver().Tick(112));
  offices.Send(a, 112, &offer);
  assert(offer.peer == "b");
  const auto saved = b.Receive(113, "a", offer);
  assert(!saved.empty() && b.total == 7 && b.voter.Installs().ready == 1);
  assert(a.View().changing_voters && a.View().last_log.index == 2);

  if (stop == Stop::kCancel) {
    assert(!a.voter.driver().CancelVoterCatchup(114, a.View().term));
  } else if (stop == Stop::kRestart) {
    a.total = 0;
    a.voter.Restart(114);
    const auto* image = a.voter.Pending();
    assert(image && image->State() == "7");
    assert(a.voter.Prepared(114, image->ticket).empty());
    a.Apply(7);
  }

  // Expiration runs before reply admission. A duplicate can neither
  // write the joint entry twice nor reopen an expired reservation.
  const bool live = stop == Stop::kNone && arrival < 122;
  const uint64_t encoded = stop == Stop::kRestart ? 0 : 1;
  assert(a.voter.Offers().outstanding == encoded);
  for (int copy = 0; copy < 2; ++copy) {
    assert(!a.voter.Complete(arrival, "b", offer.id, saved));
    const auto view = a.View();
    assert(view.changing_voters == live && view.last_log.index == (live ? 3u : 2u));
    assert(view.voters.peers.size() == (live ? 3u : 2u));
    assert(view.voters.old_peers.empty() == !live && a.total == 7);
    // A decoded answer counts once even when it came too late. A
    // previous owner's ticket has no row on the reopened voter.
    const auto seen = a.voter.Offers();
    assert(seen.encoded == encoded && seen.replies == encoded && !seen.outstanding && !seen.no_reply);
  }
}

void ChangeLeader(const fs::path& root) {
  Offices offices(root);
  auto& a = offices.a;
  auto& b = offices.b;
  auto& c = offices.c;
  auto& d = offices.d;
  assert(!a.voter.driver().Tick(100));
  offices.Send(a, 100);
  assert(a.View().leader_ready);
  const auto term = a.View().term;
  offices.Charge(a, 101, "7");
  assert(!a.voter.SaveSnapshot(101, "7"));
  offices.AddLearners(a, 102);

  Call first{};
  assert(!a.voter.driver().Tick(112));
  offices.Send(a, 112, &first);
  assert(first.peer == "b");
  offices.Charge(a, 113, "2");
  assert(a.total == 9);
  const CapturePool pool({1, 1 << 20, 1 << 20, 4096});
  CaptureRequest request{{.max_log_entries = 1}, SnapshotCheck::kRoutine, {8, 256, 4096, 4096}, 0, 1000, 1 << 20};
  request.grace = {500, 4096};
  const auto check = [&](TimeMs now) { return a.voter.ReserveCapture(pool, now, request); };
  const auto wait = std::get<Deferred>(check(113));
  assert(wait.reason == Deferred::Reason::kReplay && wait.retry_ms == 613);

  // B activates 7. Lose its answer. D gets the next turn and shares
  // the deadline that started with B, even with a fresh caller.
  assert(!b.Receive(114, "a", first).empty() && b.total == 7);
  assert(!a.voter.Complete(114, "b", first.id, {}));
  Call late{};
  assert(!a.voter.driver().Tick(123));
  offices.Send(a, 123, &late);
  assert(late.peer == "d" && std::get<Deferred>(check(123)).retry_ms == 613);
  assert(c.total == 9);

  // After the link outage A checks quorum first. C campaigns on the
  // original pair. Neither learner acquired authority in the meantime.
  assert(!a.voter.driver().Tick(224));
  assert(a.View().role == Role::kFollower && !a.View().changing_voters);
  assert(std::holds_alternative<CaptureLease>(check(224)));
  assert(!c.voter.driver().Tick(224));
  offices.Send(c, 224);
  assert(c.View().leader_ready && c.View().term > term && c.total == 9);
  assert(!c.voter.SaveSnapshot(225, "9"));
  offices.AddLearners(c, 226);

  // C's probe gave D the new term. Deliver A's old packet now. It
  // cannot install, confirm a current request or revive the old change.
  const auto reply = d.Receive(227, "a", late);
  assert(d.voter.Installs().refused == 1 && !d.voter.Installs().ready && !d.total);
  assert(a.voter.Complete(227, "b", late.id, reply) == std::errc::invalid_argument);
  assert(a.voter.Offers().outstanding == 1);
  assert(!a.voter.Complete(227, "d", late.id, reply));
  const auto traffic = a.voter.Offers();
  assert(traffic.encoded == 2 && traffic.replies == 1 && traffic.no_reply == 1 && !traffic.outstanding);
  assert(!a.View().changing_voters);

  for (TimeMs now = 236; now <= 316; now += 10) {
    assert(!c.voter.driver().Tick(now));
    offices.Send(c, now);
  }
  const auto final = c.View();
  assert(!final.changing_voters && final.voters.peers.size() == 4 && final.voters.old_peers.empty());
  assert(b.total == 9 && d.total == 9);
  assert(b.voter.Installs().ready == 2 && d.voter.Installs().ready == 1);
}

}  // namespace
}  // namespace quorumkit::raft::peer

int main() {
  char root[] = "/tmp/qk-turn.XXXXXX";
  assert(mkdtemp(root));
  using namespace quorumkit::raft::peer;
  const std::filesystem::path path(root);
  ChangeLeader(path / "election");
  for (auto arrival : {121, 122, 123}) {
    HeldReply(path / std::to_string(arrival), arrival, Stop::kNone);
  }
  HeldReply(path / "cancel", 121, Stop::kCancel);
  HeldReply(path / "restart", 121, Stop::kRestart);
  std::filesystem::remove_all(root);
}
