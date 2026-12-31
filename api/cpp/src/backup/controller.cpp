// Which members have to show the same fee book before the next step?
// Count both recovering learners after promotion. During handoff B and C
// have to answer without A. See Raft §6 for the guarded changes.
#include "controller.hpp"

#include <algorithm>
#include <array>
#include <set>
#include <span>

namespace quorumkit::backup::recovery {
namespace {

struct Stage {
  Action action;
  size_t before;
  size_t after;
};

constexpr std::array kStages{Stage{Action::kStartFirst, 1, 1},  Stage{Action::kPromoteFirst, 1, 2},
                             Stage{Action::kStartSecond, 2, 2}, Stage{Action::kPromoteSecond, 2, 3},
                             Stage{Action::kStopSeed, 3, 3},    Stage{Action::kReturnSeed, 3, 3},
                             Stage{Action::kReconcile, 3, 3},   Stage{Action::kRelease, 3, 3}};

using Names = std::span<const std::string>;

bool Same(Names actual, Names expected) {
  return actual.size() == expected.size() && std::ranges::is_permutation(actual, expected);
}

Review Applications(const Reading& reading, Names expected, const Digest& book) {
  // The host identifies each process, checks its own disk and compares
  // its application after it has applied through the fresh read.
  std::set<std::string_view> seen;
  for (const auto& replica : reading.ready) {
    if (std::ranges::find(expected, replica.peer) == expected.end() || !seen.insert(replica.peer).second ||
        replica.applied > INT64_MAX || replica.book != book) {
      return Review::kInspect;
    }
    if (replica.applied < reading.view.applied) return Review::kWait;
  }
  return seen.size() == expected.size() ? Review::kConfirmed : Review::kWait;
}

bool Outcome(const Evidence& evidence, const raft::MembershipView& approved, const raft::MembershipView& current,
             bool promotion) {
  if (!raft::peer::ValidName(evidence.record)) return false;
  if (!promotion) return !evidence.change;

  // The joint and final entries both follow the approved prefix. A
  // snapshot can move the configuration index past the actual receipt.
  // Keep a missing receipt absent even when the new list is stable.
  const auto earliest = approved.applied + 2;
  if (current.configuration_index < earliest) return false;
  if (!evidence.change) return true;
  const auto cut = *evidence.change;
  return cut.term == approved.term && cut.index >= earliest && cut.index <= current.configuration_index;
}

}  // namespace

Action Controller::NextAction(size_t records) {
  if (records == kStages.size() * 2) return Action::kFinished;
  return kStages.at(records / 2).action;
}

Action Controller::Next() const {
  Check();
  return NextAction(history_.size());
}

bool Controller::Pending() const {
  Check();
  return history_.size() % 2 != 0;
}

bool Controller::Released() const { return Next() == Action::kFinished; }

std::optional<Reading> Controller::Intent() const {
  if (!Pending()) return std::nullopt;
  return history_.back().reading;
}

std::optional<Evidence> Controller::Result(Action action) const {
  Check();
  for (const auto& step : history_) {
    if (step.action == action && step.result) return step.result;
  }
  return std::nullopt;
}

Review Controller::Validate(const Entry& event) const {
  const bool finishing = event.result.has_value();
  if (event.action == Action::kFinished || NextAction(history_.size()) != event.action ||
      finishing != (history_.size() % 2 != 0)) {
    return Review::kInspect;
  }

  const auto& stage = kStages[history_.size() / 2];
  const bool promotion = stage.before != stage.after;
  const Names roster = enrollment_.roster;
  const auto before = roster.first(stage.before);
  const auto after = roster.first(stage.after);

  // Opening the published seed starts a new election. A fresh read must
  // include a later opening entry and at least the seed configuration.
  const auto& reading = event.reading;
  const auto& view = reading.view;
  if (view.group != enrollment_.group || view.term <= enrollment_.seed.term || view.term > INT64_MAX ||
      view.applied <= enrollment_.seed.index || view.applied > INT64_MAX ||
      view.configuration_index < enrollment_.seed.index || view.configuration_index > view.applied) {
    return Review::kInspect;
  }
  if (!history_.empty()) {
    const auto& last = history_.back().reading.view;
    if (view.term < last.term || view.applied < last.applied || view.configuration_index < last.configuration_index) {
      return Review::kInspect;
    }
  }

  // A pending target and either side of a joint change still belong to
  // Raft. No controller action can turn a timeout into a fresh approval.
  if (view.target || !view.voters.old_peers.empty()) {
    if (!promotion || !finishing || (view.target && !Same(*view.target, after))) return Review::kInspect;
    const bool catching_up = view.voters.old_peers.empty() && Same(view.voters.peers, before);
    const bool joint = Same(view.voters.old_peers, before) && Same(view.voters.peers, after);
    return catching_up || joint ? Review::kWait : Review::kInspect;
  }

  auto expected = finishing ? after : before;
  if (!Same(view.voters.peers, expected)) return Review::kInspect;

  // The stop record and the following return intent both need a fresh
  // quorum without A. A new election must have followed the stop.
  if (event.action == Action::kStopSeed && !finishing && reading.leader != roster.front()) return Review::kInspect;
  if ((event.action == Action::kStopSeed && finishing) || (event.action == Action::kReturnSeed && !finishing)) {
    expected = expected.subspan(1);
    if (finishing && view.term <= history_.back().reading.view.term) return Review::kInspect;
  }
  if (std::ranges::find(expected, reading.leader) == expected.end()) return Review::kInspect;

  if (finishing && !Outcome(*event.result, history_.back().reading.view, view, promotion)) return Review::kInspect;
  return Applications(reading, expected, enrollment_.book);
}

void Controller::Begin(Action action, const Reading& before) {
  Entry intent{action, before, {}};
  if (Validate(intent) != Review::kConfirmed) throw std::logic_error("Check the outstanding action and fresh view");
  Save(std::move(intent));
}

Review Controller::Finish(Action action, const Reading& after, const Evidence& evidence) {
  Check();
  Entry entry{action, after, evidence};
  const auto verdict = Validate(entry);
  if (verdict == Review::kConfirmed) Save(std::move(entry));
  return verdict;
}

}  // namespace quorumkit::backup::recovery
