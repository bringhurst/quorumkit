#include <cassert>
#include <compare>
#include <optional>
#include <string>
#include <utility>

#include "explore.hpp"

namespace quorumkit::paxos::test {
namespace {

// A and B chose Alice in slot one. B starts a checkpoint. A's accept
// for Steve in slot two reaches B as it syncs the file. Which image
// should B publish? Try C's prepare on either side of every save.
// See Paxos Made Live, section 5.5, and Paxos Made Moderately Complex,
// section 4.2. Each event here acts on one complete generation.
enum class Fault { kNone, kIgnoreCut, kStalePromise, kStaleSuffix, kRetireFirst };
enum class Stage { kStart, kWritten, kSynced, kRenamed, kPublished, kDone };
enum class Takeover { kPrepare, kReply, kFetch, kSave, kAccept, kDone };
enum class Winner { kEmpty, kAlice, kBob };

struct Image {
  int promise = 1;
  Winner first = Winner::kAlice;
  bool receipt = false;
  bool steve = false;

  auto operator<=>(const Image&) const = default;
};

struct State {
  // B has one current generation and room for one replacement. An
  // interrupted rename may leave either name after a power cut.
  Image disk;
  std::optional<Image> next;
  Stage stage = Stage::kStart;
  bool retired = false;
  bool restarted = false;

  // A voted at ballot one in both slots. C has promised itself ballot
  // three. Two requests are in flight: A's second accept and C's prepare.
  bool delayed = true;
  Takeover takeover = Takeover::kPrepare;
  std::optional<Image> reply;
  bool installed = false;
  Winner proposal = Winner::kEmpty;
  bool adopted = false;

  // The observer remembers B's saves and C's subsequent votes at A.
  int promised = 1;
  bool saved_steve = false;
  bool published = false;
  bool missing = false;
  Winner chosen = Winner::kEmpty;

  auto operator<=>(const State&) const = default;
};

class Model {
 public:
  explicit Model(Fault fault) : fault_(fault) {}

  std::string Check(const State& state) const {
    if (state.missing) {
      return "no generation after restart";
    }
    if (state.disk.promise < state.promised) {
      return "forgot a promise";
    }
    if (state.saved_steve && !state.disk.steve) {
      return "lost a suffix vote";
    }
    if (state.disk.first != Winner::kAlice && !state.disk.receipt) {
      return "lost Alice's fee";
    }
    if (state.published && !state.disk.receipt) {
      return "cut moved backwards";
    }
    if (state.chosen == Winner::kBob) {
      return "reused Alice's slot";
    }
    if (state.takeover == Takeover::kDone) {
      if (!state.installed && state.chosen != Winner::kAlice) {
        return "skipped Alice";
      }
      if (state.saved_steve && !state.adopted) {
        return "skipped Steve";
      }
    }
    return {};
  }

  template <class Emit>
  void Expand(const State& state, Emit emit) const {
    if (!state.restarted) {
      Restart(state, false, emit);
      if (state.stage == Stage::kRenamed) {
        Restart(state, true, emit);
      }
    }

    Publish(state, emit);
    Recover(state, emit);

    if (state.delayed && state.stage != Stage::kRenamed) {
      auto next = state;
      next.delayed = false;
      if (next.disk.promise == 1) {
        next.disk.steve = true;
        next.saved_steve = true;
        emit("B saves Steve in slot 2", std::move(next));
      } else {
        emit("B rejects A's late accept", std::move(next));
      }
    }
  }

 private:
  static void Commit(State& state) {
    state.disk = state.next.value();
    state.next.reset();
    state.published = true;
  }

  static void Restart(State state, bool replacement, auto emit) {
    if (replacement) {
      Commit(state);
    } else if (state.retired && !state.published) {
      state.missing = true;
    }
    state.next.reset();
    state.stage = Stage::kDone;
    state.restarted = true;
    emit(replacement ? "restart B with replacement" : "restart B", std::move(state));
  }

  void Publish(State state, auto emit) const {
    switch (state.stage) {
      case Stage::kStart:
        state.next = state.disk;
        state.next->first = Winner::kEmpty;
        state.next->receipt = true;
        state.stage = Stage::kWritten;
        emit("write B's checkpoint through slot 1", std::move(state));
        return;

      case Stage::kWritten:
        state.stage = Stage::kSynced;
        emit("sync replacement", std::move(state));
        return;

      case Stage::kSynced:
        if (fault_ == Fault::kRetireFirst && !state.retired) {
          state.retired = true;
          emit("retire old generation", std::move(state));
          return;
        }

        // Once the name changes, serialize further saves behind the
        // directory sync. An earlier save calls for a fresh suffix.
        if ((state.disk.promise != state.next->promise && fault_ != Fault::kStalePromise) ||
            (state.disk.steve != state.next->steve && fault_ != Fault::kStaleSuffix)) {
          state.next.reset();
          state.stage = Stage::kStart;
          emit("discard stale replacement", std::move(state));
          return;
        }

        state.stage = Stage::kRenamed;
        emit("rename replacement", std::move(state));
        return;

      case Stage::kRenamed:
        Commit(state);
        state.stage = Stage::kPublished;
        emit("sync B's directory", std::move(state));
        return;

      case Stage::kPublished:
        state.retired = true;
        state.stage = Stage::kDone;
        emit("retire old generation", std::move(state));
        return;

      case Stage::kDone:
        return;
    }
  }

  void Recover(State state, auto emit) const {
    switch (state.takeover) {
      case Takeover::kPrepare:
        if (state.stage == Stage::kRenamed) {
          return;
        }
        state.disk.promise = 3;
        state.promised = 3;
        state.reply = state.disk;
        state.takeover = Takeover::kReply;
        emit("B promises ballot 3", std::move(state));
        return;

      case Takeover::kReply:
        state.takeover = state.reply->receipt && fault_ != Fault::kIgnoreCut ? Takeover::kFetch : Takeover::kSave;
        emit("C receives B's promise", std::move(state));
        return;

      case Takeover::kFetch:
        assert(state.disk.receipt);
        state.installed = true;
        state.takeover = Takeover::kSave;
        emit("C installs Alice's receipt", std::move(state));
        return;

      case Takeover::kSave:
        if (!state.installed) {
          state.proposal = state.reply->first == Winner::kEmpty ? Winner::kBob : state.reply->first;
        }
        state.adopted = state.reply->steve;
        state.takeover = Takeover::kAccept;
        emit("C saves the open slots", std::move(state));
        return;

      case Takeover::kAccept:
        // A can still accept in either slot. A and C form a majority
        // even when B would reject an accept below its cut.
        state.chosen = state.proposal;
        state.takeover = Takeover::kDone;
        emit("A votes with C", std::move(state));
        return;

      case Takeover::kDone:
        return;
    }
  }

  Fault fault_;
};

void Run(Fault fault, const std::string& expected) {
  auto result = simulation::Explore(State{}, Model(fault), 10000);
  result.Print("checkpoint");
  assert(!result.cutoffs && result.failure == expected);
  if (fault == Fault::kNone) {
    assert(result.states == 220 && result.transitions == 520);
    assert(result.depth == 12 && result.terminals == 10);
  }
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  using quorumkit::paxos::test::Fault;
  using quorumkit::paxos::test::Run;

  Run(Fault::kNone, "");
  Run(Fault::kIgnoreCut, "reused Alice's slot");
  Run(Fault::kStalePromise, "forgot a promise");
  Run(Fault::kStaleSuffix, "lost a suffix vote");
  Run(Fault::kRetireFirst, "no generation after restart");
}
