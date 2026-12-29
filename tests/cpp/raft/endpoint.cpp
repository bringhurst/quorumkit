#include "endpoint.hpp"

#include <cassert>
#include <cstdlib>
#include <filesystem>

// The front desk (B) saved the edit. Can the ferry (C) answer for it?
// Check the sender before counting the reply. With the ferry offline,
// the leader needs B's own answer to commit (Raft, section 5.3).

namespace {

namespace fs = std::filesystem;
namespace raft = quorumkit::raft;
using raft::peer::Endpoint;
using raft::peer::Update;

bool Same(raft::LogPosition left, raft::LogPosition right) {
  return left.term == right.term && left.index == right.index;
}

raft::ReplicaView View(Endpoint& voter) {
  raft::ReplicaView view;
  assert(!voter.driver().GetView(view));
  return view;
}

raft::TimeMs Tick(Endpoint& voter) {
  const auto now = voter.driver().NextDeadline().value();
  assert(!voter.driver().Tick(now));
  return now;
}

// C is offline. End every call to C with a transport error.
raft::peer::Call ToB(Endpoint& a, raft::TimeMs now) {
  std::optional<raft::peer::Call> result;
  for (auto& call : a.TakeRequests()) {
    if (call.peer == "b") {
      assert(!result);
      result = std::move(call);
    } else {
      assert(call.peer == "c");
      assert(!a.Complete(now, "c", call.id, {}));
    }
  }

  return std::move(result.value());
}

void Exchange(Endpoint& a, Endpoint& b, raft::TimeMs now) {
  const auto call = ToB(a, now);
  const auto reply = b.Receive(now, "a", call.packet);
  assert(!a.Complete(now, "b", call.id, reply));
}

raft::TimeMs Elect(Endpoint& a, Endpoint& b) {
  auto now = Tick(a);
  const auto old = ToB(a, now);
  const auto late = b.Receive(now, "a", old.packet);
  a.Restart(now);

  now = Tick(a);
  const auto pre_vote = ToB(a, now);
  assert(pre_vote.id != old.id);
  assert(!a.Complete(now, "b", old.id, late));
  assert(a.TakeRequests().empty());

  const auto grant = b.Receive(now, "a", pre_vote.packet);
  assert(!a.Complete(now, "b", pre_vote.id, grant));
  const auto vote = ToB(a, now);
  const auto before = View(b).term;
  try {
    b.Receive(now, "c", vote.packet);
    assert(false);
  } catch (const std::system_error& e) {
    assert(e.code() == std::errc::invalid_argument);
  }
  assert(View(b).term == before);

  const auto yes = b.Receive(now, "a", vote.packet);
  assert(View(b).term > before);
  assert(!a.Complete(now, "b", vote.id, yes));
  Exchange(a, b, now);
  assert(View(a).leader_ready);
  return now;
}

void Corrections(const fs::path& root) {
  const raft::VoterConfiguration voters{{"a", "b", "c"}, {}};
  Endpoint a({"registry", "a", voters}, {}, root / "a", true, true, 0);
  Endpoint b({"registry", "b", voters}, {}, root / "b", true, true, 0);
  auto now = Elect(a, b);

  const std::string edit("A\0B", 3);
  raft::LogPosition position;
  assert(!a.driver().Submit(now, View(a).term, edit, position));
  assert(a.TakeUpdates().empty());

  const auto append = ToB(a, now);
  const auto saved = b.Receive(now, "a", append.packet);
  assert(a.Complete(now, "c", append.id, saved) == std::errc::invalid_argument);
  assert(a.TakeUpdates().empty());
  assert(b.TakeUpdates().empty());

  assert(!a.Complete(now, "b", append.id, saved));
  const auto changes = a.TakeUpdates();
  assert(changes.size() == 1 && changes.front().kind == Update::Kind::kCommand);
  assert(Same(changes.front().position, position) && changes.front().data == edit);
  assert(!a.Complete(now, "b", append.id, saved));
  assert(a.TakeUpdates().empty());

  // B has the entry. It needs a new message from A to learn the commit.
  b.Restart(now);
  assert(b.TakeUpdates().empty());
  now = Tick(a);
  Exchange(a, b, now);
  const auto replay = b.TakeUpdates();
  assert(replay.size() == 1 && replay.front().data == edit);
  assert(Same(replay.front().position, position));
  assert(!b.SaveSnapshot(now, "paid"));
}

void Reopen(const fs::path& path) {
  Endpoint b({"registry", "b", {}}, {}, path, false, true, 0);
  const auto recovered = b.TakeUpdates();
  assert(recovered.size() == 1 && recovered.front().kind == Update::Kind::kSnapshot);
  assert(recovered.front().data == "paid");
  assert(Same(recovered.front().position, View(b).snapshot));
  assert(View(b).voters.peers.size() == 3);
}

}  // namespace

int main() {
  auto path = (fs::temp_directory_path() / "qk-peer.XXXXXX").string();
  assert(mkdtemp(path.data()));

  Corrections(path);
  Reopen(fs::path(path) / "b");
  fs::remove_all(path);
}
