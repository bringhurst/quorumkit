// A offered the same book to B and D. C wins the next election before
// D sees its packet. Which image can D install? See Raft sections 6 and 7.
#include <unistd.h>

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>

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
  explicit Offices(const fs::path& root)
      : a{{{"fees", "a", {{"a", "c"}, {}}}, Timing(), root / "a", true, "fees/1", 0}},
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

  void AddLearners(Desk& from, TimeMs now) {
    MembershipRead read;
    MembershipView current;
    assert(!from.voter.driver().BeginMembershipRead(now, from.View().term, read));
    Send(from, now);
    assert(!from.voter.driver().CheckMembershipRead(read, current));
    assert(!from.voter.driver().ChangeVoters(now, current, {"a", "b", "c", "d"}));
    Send(from, now);
  }

  Desk a, b, c, d;

 private:
  const std::map<std::string, Desk*> routes{{"a", &a}, {"b", &b}, {"c", &c}, {"d", &d}};
};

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
  assert(!a.voter.Complete(227, "d", late.id, reply));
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
  quorumkit::raft::peer::ChangeLeader(root);
  std::filesystem::remove_all(root);
}
