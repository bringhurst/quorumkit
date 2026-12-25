#include "explore.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <compare>
#include <cstdint>
#include <string>
#include <variant>

#include "history.hpp"

namespace quorumkit::abd::test {
namespace {

// Ada reaches one door. Can Bo see Steve and Charlie later see Moon?
// Separate the moment a server reads its disk from the moment the caller
// sees its reply. Try every order of both events. See ABD, section 4,
// and Lynch and Shvartsman, section 4.1 for the race between two writers.
enum class Trial { kSign, kRace };
enum class Fault { kNone, kSkipCopy, kCountTwice, kReuseTag };
enum class Read { kCopy, kCheckReports };
enum class Phase { kIdle, kQuery, kCopy, kDone };
enum class Mail { kRequest, kReply, kDelivered };
enum class Name { kMoon, kSteve, kShirley };

std::string Text(Name name) {
  if (name == Name::kMoon) {
    return "Moon";
  }
  return name == Name::kSteve ? "Steve" : "Shirley";
}

struct Cell {
  int tag = 0;  // Two times the counter plus the writer's number.
  Name name = Name::kMoon;

  auto operator<=>(const Cell&) const = default;
};

struct Client {
  Phase phase = Phase::kIdle;
  std::array<Mail, 3> mail{};
  std::array<Cell, 3> replies{};
  Cell selected;

  auto operator<=>(const Client&) const = default;
};

struct State {
  std::array<Cell, 3> disk{};
  std::array<Client, 3> client{};
  int first_writer = -1;
  bool collision = false;

  auto operator<=>(const State&) const = default;
};

class Model {
 public:
  Model(Trial trial, Fault fault, Read read = Read::kCopy) : trial_(trial), fault_(fault), read_(read) {}

  State Start() const {
    State state;
    if (trial_ == Trial::kRace) {
      state.client[0].phase = Phase::kQuery;
      state.client[1].phase = Phase::kQuery;
    }
    return state;
  }

  template <class Emit>
  void Expand(const State& state, Emit emit) const {
    if (trial_ == Trial::kSign && state.client[1].phase == Phase::kIdle) {
      for (int server = 0; server < 3; ++server) {
        State next = state;
        next.disk[server] = {2, Name::kSteve};
        next.client[1].phase = Phase::kQuery;
        emit("writer stops after server " + std::to_string(server), next);
      }
      return;
    }

    for (int id = 0; id < 3; ++id) {
      const auto& client = state.client[id];
      if (client.phase == Phase::kIdle) {
        continue;
      }
      for (int peer = 0; peer < 3; ++peer) {
        const auto edge = std::to_string(id) + " at " + std::to_string(peer);
        State next = state;
        switch (client.mail[peer]) {
          case Mail::kRequest:
            Serve(next, id, peer);
            emit((client.phase == Phase::kQuery ? "query " : "copy ") + edge, next);
            break;
          case Mail::kReply:
            Receive(next, id, peer);
            emit("reply to " + edge, next);
            break;
          case Mail::kDelivered:
            if (fault_ == Fault::kCountTwice && client.phase == Phase::kCopy) {
              Complete(next, id);
              emit("count the same reply twice for " + edge, next);
            }
            break;
        }
      }
    }
  }

  std::string Check(const State& state) const {
    if (state.collision) {
      return "one tag names two values";
    }
    const auto done = [&](int id) { return state.client[id].phase == Phase::kDone; };
    History sign("Moon");
    sign.BeginWrite({0, 1}, "Steve");
    if (trial_ == Trial::kRace) {
      sign.BeginWrite({1, 1}, "Shirley");
      if (state.first_writer < 0) {
        return {};
      }
      const int first = state.first_writer;
      sign.Written({static_cast<uint64_t>(first), 1});
      if (done(1 - first)) {
        sign.Written({static_cast<uint64_t>(1 - first), 1});
      }
    } else if (done(1)) {
      sign.BeginRead({1, 1});
      sign.Read({1, 1}, Text(state.client[1].selected.name));
    }

    if (done(2)) {
      sign.BeginRead({2, 1});
      sign.Read({2, 1}, Text(state.client[2].selected.name));
    }
    if (std::holds_alternative<Conflict>(sign.Check())) {
      return "no legal register history";
    }

    // Either order of concurrent writes can satisfy the customer. The
    // protocol also promises to pick the greater tag after both finish.
    if (trial_ == Trial::kRace && done(2)) {
      const auto& a = state.client[0].selected;
      const auto& b = state.client[1].selected;
      if (state.client[2].selected != (a.tag < b.tag ? b : a)) {
        return "lost the highest completed write";
      }
    }
    return {};
  }

 private:
  void Serve(State& state, int id, int peer) const {
    auto& client = state.client[id];
    auto& disk = state.disk[peer];
    if (client.phase == Phase::kQuery) {
      client.replies[peer] = disk;
    } else if (disk.tag < client.selected.tag) {
      disk = client.selected;
    } else if (disk.tag == client.selected.tag && disk.name != client.selected.name) {
      state.collision = true;
    }

    // An outstanding copy can change a disk after completion. Its reply
    // can no longer affect the caller.
    client.mail[peer] = client.phase == Phase::kDone ? Mail::kDelivered : Mail::kReply;
  }

  void Receive(State& state, int id, int peer) const {
    auto& client = state.client[id];
    client.mail[peer] = Mail::kDelivered;
    // At the second reply, selected still holds the first server's answer.
    const bool matches = client.selected == client.replies[peer];
    if (client.phase == Phase::kQuery && client.replies[peer].tag > client.selected.tag) {
      client.selected = client.replies[peer];
    }
    client.replies[peer] = {};
    if (std::count(client.mail.begin(), client.mail.end(), Mail::kDelivered) < 2) {
      return;
    }
    const bool writer = trial_ == Trial::kRace && id != 2;
    const bool skip = fault_ == Fault::kSkipCopy || (read_ == Read::kCheckReports && matches);
    if (client.phase == Phase::kCopy || (!writer && skip)) {
      Complete(state, id);
      return;
    }

    // Drop the unused query. It can only produce a late read-only reply.
    if (writer) {
      const int counter = client.selected.tag / 2 + 1;
      client.selected = {fault_ == Fault::kReuseTag ? 2 : 2 * counter + id, id == 0 ? Name::kSteve : Name::kShirley};
    }
    client.phase = Phase::kCopy;
    client.mail.fill(Mail::kRequest);
    client.replies = {};
  }

  void Complete(State& state, int id) const {
    auto& client = state.client[id];
    for (auto& mail : client.mail) {
      if (client.phase == Phase::kQuery || mail == Mail::kReply) {
        mail = Mail::kDelivered;
      }
    }
    client.phase = Phase::kDone;
    client.replies = {};

    if (trial_ == Trial::kRace && state.first_writer < 0) {
      state.first_writer = id;
    }
    if (id != 2 && state.client[1].phase == Phase::kDone &&
        (trial_ == Trial::kSign || state.client[0].phase == Phase::kDone)) {
      state.client[2].phase = Phase::kQuery;
    }
  }

  Trial trial_;
  Fault fault_;
  Read read_;
};

enum class First { kWrite, kShortRead };

// Count every pair of responder sets on five servers. Two matching
// replies can leave three other doors showing Moon.
int StaleReads(First first, int saves, int queries) {
  int stale = 0;
  for (unsigned saved = 0; saved < 32; ++saved) {
    if (std::popcount(saved) != saves) {
      continue;
    }
    for (unsigned answers = 0; answers < 32; ++answers) {
      if (std::popcount(answers) != queries) {
        continue;
      }
      History sign("Moon");
      sign.BeginWrite({0, 1}, "Steve");
      if (first == First::kShortRead) {
        // Bo returned the interrupted writer's name on the strength of these copies.
        sign.BeginRead({2, 1});
        sign.Read({2, 1}, "Steve");
      } else {
        sign.Written({0, 1});
      }

      sign.BeginRead({1, 1});
      sign.Read({1, 1}, (saved & answers) ? "Steve" : "Moon");
      stale += std::holds_alternative<Conflict>(sign.Check());
    }
  }
  return stale;
}

void Run(const std::string& name, Trial trial, Fault fault, const std::string& failure, Read read = Read::kCopy) {
  const Model model(trial, fault, read);
  const auto result = simulation::Explore(model.Start(), model, 250000);
  result.Print(name);
  assert(result.cutoffs == 0 && result.failure == failure);
  assert(failure.empty() ? result.terminals > 0 : !result.path.empty());
}

}  // namespace
}  // namespace quorumkit::abd::test

int main() {
  using namespace quorumkit::abd::test;
  const Model tiny(Trial::kSign, Fault::kNone);
  assert(quorumkit::simulation::Explore(tiny.Start(), tiny, 1).cutoffs > 0);
  assert(StaleReads(First::kWrite, 2, 3) == 10);
  assert(StaleReads(First::kWrite, 3, 3) == 0);
  assert(StaleReads(First::kShortRead, 2, 2) == 30);
  assert(StaleReads(First::kShortRead, 4, 2) == 0);

  Run("sign", Trial::kSign, Fault::kNone, "");
  Run("matching-sign", Trial::kSign, Fault::kNone, "", Read::kCheckReports);
  Run("skip-copy", Trial::kSign, Fault::kSkipCopy, "no legal register history");
  Run("duplicate-ack", Trial::kSign, Fault::kCountTwice, "no legal register history");
  Run("race", Trial::kRace, Fault::kNone, "");
  Run("matching-race", Trial::kRace, Fault::kNone, "", Read::kCheckReports);
  Run("reuse-tag", Trial::kRace, Fault::kReuseTag, "one tag names two values");
}
