#include <cassert>
#include <chrono>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "quorumkit/raft/peer.hpp"
#include "quorumkit/transport.h"

// Can the leader commit with one missing route? Run A from C++ and B
// through the C interface. Give both voters the same two routes. Leave C
// in the voter list. See Raft, sections 5.2, 5.3 and 7.
namespace {

using namespace std::chrono_literals;
using quorumkit::raft::AppliedData;
using quorumkit::raft::Peer;

const char kGroup[] = "night shift";
const char kA[] = "New York";
const char kB[] = "London";
const char* const kVoters[] = {kA, kB, "no route"};
const std::string kEdit("a\0\xff", 3);

template <class Error, class Call>
void Refuses(Call call) {
  try {
    call();
    assert(false);
  } catch (const Error&) {
  }
}

void Correction() {
  AppliedData applied{};
  auto apply = [&](AppliedData edit) { applied = std::move(edit); };
  auto a = Peer::Create({kGroup, kA, "left", apply}, {std::begin(kVoters), std::end(kVoters)}, 0);
  Refuses<std::invalid_argument>([&] { a.Step(0ms); });
  Refuses<std::invalid_argument>([&] { a.Connect("a", 0ms); });
  Refuses<std::invalid_argument>([&] { a.Connect("a", 60001ms); });
  Refuses<std::invalid_argument>([&] { a.Connect(kEdit, 1s); });
  Refuses<std::runtime_error>([&] { a.Connect("b", 1s); });

  a.Connect("a", 1s);
  Refuses<std::logic_error>([&] { a.Connect("a", 1s); });
  Refuses<std::invalid_argument>([&] { a.Step(-1ms); });
  Refuses<std::invalid_argument>([&] { a.Step(std::chrono::milliseconds(1ULL << 32)); });
  std::thread other([&] { Refuses<std::logic_error>([&] { a.Step(0ms); }); });
  other.join();

  quorumkit_raft_peer* b;
  const quorumkit_raft_peer_options options{kGroup, kB, "right", QUORUMKIT_RAFT_BOOTSTRAP, {kVoters, 3}, "sign/1"};
  assert(quorumkit_raft_peer_open(&options, 10, &b) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_wait(b, 10, 0) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_connect(b, "a", 1000) == QUORUMKIT_RAFT_PEER_CONFIG);
  assert(quorumkit_raft_peer_connect(b, "b", 1000) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_wait(b, 9, 0) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_step(b, 9) == QUORUMKIT_RAFT_PEER_INVALID);

  // The first step reaches A's election deadline. B's clock stays put.
  a.Step();
  assert(a.TakeRequests().empty());
  quorumkit_raft_effect update{};
  auto step = [&] {
    a.Step(1ms);
    assert(a.TakeRequests().empty());
    assert(quorumkit_raft_peer_wait(b, 10, 1) == QUORUMKIT_RAFT_PEER_OK);
    assert(quorumkit_raft_peer_step(b, 10) == QUORUMKIT_RAFT_PEER_OK);
    return quorumkit_raft_peer_next(b, &update);
  };

  while (!a.GetStatus().leader_ready) {
    assert(step() == QUORUMKIT_RAFT_PEER_EMPTY);
  }

  const auto position = a.Propose(a.GetStatus().term, kEdit);
  auto result = step();
  while (result == QUORUMKIT_RAFT_PEER_EMPTY) {
    result = step();
  }
  assert(result == QUORUMKIT_RAFT_PEER_OK);

  assert(applied.data == kEdit && applied.position.term == position.term && applied.position.index == position.index);
  assert(update.kind == QUORUMKIT_RAFT_APPLY);
  assert(update.position.term == position.term && update.position.index == position.index);
  assert(std::string_view(reinterpret_cast<const char*>(update.bytes.data), update.bytes.size) == kEdit);
  assert(quorumkit_raft_peer_wait(b, 10, 0) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  assert(quorumkit_raft_peer_step(b, 10) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  assert(quorumkit_raft_peer_next(b, &update) == QUORUMKIT_RAFT_PEER_EMPTY);
  assert(quorumkit_raft_peer_next(b, &update) == QUORUMKIT_RAFT_PEER_EMPTY);

  assert(quorumkit_raft_peer_snapshot(b, 10, update.bytes) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_peer_close(b);

  AppliedData copy{};
  auto update_copy = [&](AppliedData entry) { copy = std::move(entry); };
  auto prepare = [&](AppliedData image) {
    assert(image.data == kEdit);
    return [&, saved = std::move(image)]() mutable { update_copy(std::move(saved)); };
  };
  auto recovered = Peer::Reopen({kGroup, kB, "right", update_copy, prepare, "sign/1"});
  assert(copy.data == kEdit && copy.position.index == position.index);
  recovered.Connect("b", 1s);

  const auto next = a.Propose(a.GetStatus().term, {});
  while (recovered.GetStatus().applied < next.index) {
    a.Step(1ms);
    recovered.Step(1ms);
  }

  assert(applied.data.empty() && applied.position.index == next.index);
  assert(copy.data.empty() && copy.position.index == next.index);
}

// Both listeners know B's key from the start. Only a voter entry can
// give B a vote. A needs B for the next edit and for the joint removal.
void Resize() {
  AppliedData applied{}, copy{};
  auto a = Peer::Create({kGroup, kA, "first", [&](AppliedData entry) { applied = std::move(entry); }}, {kA}, 0);
  a.Connect("a", 1s);
  a.Step();
  const auto term = a.GetStatus().term;
  const auto start = a.CheckMembership(a.ReadMembership(term)).value();

  {
    auto b = Peer::JoinAsLearner({kGroup, kB, "second", [&](AppliedData entry) { copy = std::move(entry); }});
    b.Connect("b", 1s);
    auto step = [&] {
      a.Step(1ms);
      b.Step(1ms);
    };

    const auto add = a.AddVoter(kB, start);
    while (!a.CheckChange(add)) {
      step();
    }

    const auto edit = a.Propose(term, kEdit);
    assert(applied.data.empty());
    while (copy.data.empty()) {
      step();
    }
    assert(copy.data == kEdit && applied.data == kEdit && copy.position.index == edit.index);

    const auto read = a.ReadMembership(term);
    while (!a.CheckMembership(read)) {
      step();
    }
    const auto pair = a.CheckMembership(read).value();
    assert(pair.configuration_index == a.CheckChange(add)->position.index && pair.voters.peers.size() == 2);

    const auto remove = a.RemoveVoter(kB, pair);
    assert(!a.CheckChange(remove));
    while (!a.CheckChange(remove)) {
      step();
    }
  }

  const auto alone = a.Propose(term, "Shirley");
  assert(applied.data == "Shirley" && applied.position.index == alone.index);
}

// A saves the largest legal state before B has a vote. Move the whole
// image over the live link. The suffix must add 2 exactly once on B.
void FullImage() {
  constexpr size_t kLimit = 64 * 1024 * 1024;
  std::string image(kLimit, '\0');
  image.front() = 7;
  image.back() = 'x';
  const auto never = [](AppliedData) -> Peer::Activate { throw std::logic_error("Unexpected restore"); };
  auto a = Peer::Create({kGroup, kA, "book-a", [](AppliedData) {}, never, "large-sum/1"}, {kA}, 0);
  a.Connect("a", 9s);
  a.Step();
  const auto term = a.GetStatus().term;
  const auto cut = a.Propose(term, "7");
  a.Snapshot(image);
  const auto fee = a.Propose(term, "2");
  const auto current = a.CheckMembership(a.ReadMembership(term)).value();

  quorumkit_raft_peer* b;
  const quorumkit_raft_peer_options options{kGroup, kB, "book-b", QUORUMKIT_RAFT_JOIN_AS_LEARNER, {}, "large-sum/1"};
  assert(quorumkit_raft_peer_open(&options, Peer::Now(), &b) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_connect(b, "b", 9000) == QUORUMKIT_RAFT_PEER_OK);
  const auto add = a.AddVoter(kB, current);
  unsigned total = 0;
  while (!a.CheckChange(add) || total != 9) {
    a.Step(1ms);
    assert(quorumkit_raft_peer_wait(b, Peer::Now(), 1) == QUORUMKIT_RAFT_PEER_OK);
    assert(quorumkit_raft_peer_step(b, Peer::Now()) == QUORUMKIT_RAFT_PEER_OK);

    for (;;) {
      quorumkit_raft_effect update;
      const auto result = quorumkit_raft_peer_next(b, &update);
      if (result == QUORUMKIT_RAFT_PEER_EMPTY) {
        break;
      }
      assert(result == QUORUMKIT_RAFT_PEER_OK);
      const std::string_view bytes(reinterpret_cast<const char*>(update.bytes.data), update.bytes.size);
      if (update.kind == QUORUMKIT_RAFT_PREPARE_IMAGE) {
        assert(!total && bytes == image && update.position.index == cut.index && update.position.term == cut.term);
        assert(quorumkit_raft_peer_prepared(b, update.ticket) == QUORUMKIT_RAFT_PEER_OK);
      } else if (update.kind == QUORUMKIT_RAFT_RESTORE) {
        assert(!total && update.position.index == cut.index);
        total = 7;
      } else {
        assert(update.kind == QUORUMKIT_RAFT_APPLY && total == 7 && bytes == "2");
        assert(update.position.index == fee.index && update.position.term == fee.term);
        total += 2;
      }
    }
  }

  quorumkit_raft_application_progress progress;
  assert(quorumkit_raft_peer_progress(b, &progress) == QUORUMKIT_RAFT_PEER_OK);
  assert(progress.last_update.index == fee.index && progress.last_update.term == fee.term);
  quorumkit_raft_peer_close(b);

  // Switch hosts on the same directory. Commit evidence for the suffix
  // must arrive from A before the new application can read 9.
  total = 0;
  auto restore = [&](AppliedData saved) {
    assert(!total && saved.data == image && saved.position.index == cut.index);
    return [&] { total = 7; };
  };
  auto apply = [&](AppliedData entry) {
    assert(total == 7 && entry.data == "2" && entry.position.index == fee.index);
    total += 2;
  };
  auto reopened = Peer::Reopen({kGroup, kB, "book-b", apply, restore, "large-sum/1"});
  assert(total == 7);
  reopened.Connect("b", 9s);
  while (!reopened.HasApplied({kGroup, fee})) {
    a.Step(1ms);
    reopened.Step(1ms);
  }
  assert(total == 9);
}

// Give A its own transport so we can see exactly which replies leave B.
void FailedApply() {
  struct Failed {};
  auto a = Peer::Create({kGroup, kA, "caller", [](AppliedData) {}}, {kA, kB}, 0);
  auto b = Peer::Create({kGroup, kB, "server", [](AppliedData) { throw Failed{}; }}, {kA, kB});
  b.Connect("b", 1s);

  quorumkit_transport* raw;
  assert(quorumkit_transport_open(kGroup, kA, "a", 1000, &raw) == QUORUMKIT_TRANSPORT_OK);
  std::unique_ptr<quorumkit_transport, decltype(&quorumkit_transport_close)> network(raw, quorumkit_transport_close);
  auto duplicate = Peer::Create({kGroup, kA, "duplicate", [](AppliedData) {}}, {kA, kB});
  Refuses<std::runtime_error>([&] { duplicate.Connect("a", 1s); });

  auto call = [&](const std::string& packet) {
    uint64_t number;
    const auto* data = reinterpret_cast<const uint8_t*>(packet.data());
    assert(quorumkit_transport_send(raw, kB, data, packet.size(), &number) == QUORUMKIT_TRANSPORT_OK);
    return number;
  };

  auto answer = [&](uint64_t number) {
    quorumkit_transport_event event;
    auto result = quorumkit_transport_next(raw, 1, &event);
    while (result == QUORUMKIT_TRANSPORT_IDLE) {
      b.Step(1ms);
      result = quorumkit_transport_next(raw, 1, &event);
    }

    assert(result == QUORUMKIT_TRANSPORT_OK);
    assert(event.number == number && event.peer == std::string_view(kB));
    return event;
  };

  assert(answer(call("bad packet")).kind == QUORUMKIT_TRANSPORT_LOST);
  auto now = a.GetStatus().deadline_ms;
  a.Tick(now);
  Refuses<std::logic_error>([&] { a.Connect("a", 1s); });

  auto exchange = [&] {
    auto requests = a.TakeRequests();
    assert(requests.size() == 1);
    const auto& request = requests.front();
    Refuses<std::invalid_argument>([&] { (void)b.Receive(kA, request.data); });
    Refuses<std::invalid_argument>([&] { b.Complete(request.ticket, kA, {}); });

    const auto reply = answer(call(request.data));
    assert(reply.kind == QUORUMKIT_TRANSPORT_REPLY);
    a.Complete(request.ticket, kB, {reinterpret_cast<const char*>(reply.data), reply.size}, now);
  };

  exchange();  // Pre-vote.
  exchange();  // Vote.
  exchange();  // Opening entry.
  const auto edit = a.Propose(a.GetStatus().term, kEdit, now);
  exchange();
  assert(a.GetStatus().applied == edit.index && b.GetStatus().applied < edit.index);

  now = a.GetStatus().deadline_ms;
  a.Tick(now);
  Refuses<Failed>(exchange);
  Refuses<Peer::Stopped>([&] { b.Step(0ms); });

  quorumkit_transport_event lost;
  assert(quorumkit_transport_next(raw, 2000, &lost) == QUORUMKIT_TRANSPORT_OK);
  assert(lost.kind == QUORUMKIT_TRANSPORT_LOST);
}

}  // namespace

int main() {
  Correction();
  Resize();
  FullImage();
  FailedApply();
}
