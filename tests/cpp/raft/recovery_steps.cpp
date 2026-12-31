// The first promotion reply never arrives. Restart with each half of a
// joint change visible, then with the final list. A promotion can only
// run once. Keep the gate closed through every incomplete record.
#include <cstdlib>
#include <iostream>

#include "controller.hpp"
#include "recovery_book.hpp"

namespace {

using namespace drill;
using namespace recovery;

Reading Read(std::string_view voters, uint64_t index, bool seed_off = false) {
  Reading reading{};
  reading.leader = seed_off || index >= 7 ? "b" : "a";
  auto& view = reading.view;
  view.group = "fees-east";
  view.term = index < 7 ? 3 : 4;
  view.configuration_index = index == 2 ? 1 : std::min<uint64_t>(index, 6);
  view.applied = index;
  for (char local : voters) {
    std::string name(1, local);
    view.voters.peers.push_back(name);
    if (local != 'a' || !seed_off) reading.ready.push_back({name, index, backup::Hash(kBook)});
  }
  return reading;
}

enum class Fault { kNone, kBefore, kAfter, kSync };

struct Run {
  fs::path path;
  Ticket ticket;
  Fault fault = Fault::kNone;

  Controller Open() const { return Controller::Resume(path, ticket, kBudget); }

  template <class Write>
  void Publish(Action next, bool finish, Write write) const {
    if (fault != Fault::kNone) {
      auto owner = Open();
      const auto* variable = fault == Fault::kSync ? "QUORUMKIT_FAIL_DIRECTORY_SYNC" : "QUORUMKIT_RENAME_IO_ERROR";
      assert(setenv(variable, path.c_str(), 1) == 0);
      if (fault == Fault::kAfter) assert(setenv("QUORUMKIT_ERROR_AFTER_RENAME", "1", 1) == 0);
      Reject<std::system_error>([&] { write(owner); });
      assert(unsetenv(variable) == 0);
      assert(unsetenv("QUORUMKIT_ERROR_AFTER_RENAME") == 0);
      Reject<std::runtime_error>([&] { (void)owner.Released(); });
    }

    // Reconcile the visible record after every error. Even before the
    // external action runs, a durable intent rules out a second call.
    auto recovered = Open();
    if (fault == Fault::kNone || fault == Fault::kBefore) {
      assert(recovered.Next() == next && recovered.Pending() == finish);
      write(recovered);
    }
    assert(recovered.Pending() != finish);
    assert(recovered.Result(next).has_value() == finish);
  }

  void Begin(Action next, const Reading& before) const {
    Publish(next, false, [&](Controller& owner) {
      assert(!owner.Pending() && owner.Next() == next && !owner.Released());
      owner.Begin(next, before);
    });
  }

  void Finish(Action next, const Reading& after, const Evidence& proof) const {
    Publish(next, true, [&](Controller& owner) {
      assert(owner.Next() == next && owner.Pending() && !owner.Released());
      auto original = owner.Intent();
      assert(original);
      Reject<std::logic_error>([&] { owner.Begin(next, *original); });
      assert(owner.Finish(next, after, proof) == Review::kConfirmed);
    });
  }
};

Run Prepare(const fs::path& root) {
  const auto approval = Approve(root);
  const auto workspace = Private(root / "restore");
  const auto ticket = approval.Issue(workspace);
  const auto directory = Private(root / "operator");
  {
    auto site = backup::Directory(root / "site");
    auto claim = Claim::Create(workspace, approval, kBudget);
    claim.Download(kKey, *site, kBudget, Wait(), CheckSource);
    Reject<std::runtime_error>([&] { (void)Controller::Create(directory, claim, kBudget); });
    Seed seed(std::move(claim), {"fees-east", "a", "receipts/1", kBudget});
    CheckSource(seed.Source());
    seed.Begin(Seed::Mode::kCreate);
    seed.Build();
    assert(seed.Reopen() == kBook);
    assert(seed.Publish().target.index == 1);
  }
  auto owner = Claim::Resume(workspace, ticket);
  {
    auto controller = Controller::Create(directory, owner, kBudget);
    Reject<std::system_error>([&] { (void)Controller::Resume(directory, ticket, kBudget); });
    assert(!controller.Released());
  }
  Reject<std::runtime_error>([&] { (void)Controller::Create(directory, owner, kBudget); });
  const auto second = Private(root / "second-operator");
  Reject<std::runtime_error>([&] { (void)Controller::Create(second, owner, kBudget); });
  assert(fs::is_empty(second));

  auto wrong = ticket;
  ++wrong.generation;
  Reject<std::invalid_argument>([&] { (void)Controller::Resume(directory, wrong, kBudget); });
  wrong = ticket;
  wrong.decision.back() ^= 1;
  Reject<std::invalid_argument>([&] { (void)Controller::Resume(directory, wrong, kBudget); });
  return {directory, ticket};
}

void Promote(const Run& run, Action action, const Reading& before, const Reading& after, bool lost) {
  run.Begin(action, before);
  const Evidence missing{"observed-after-restart", {}};
  {
    auto owner = run.Open();
    // The old stable list leaves the call unresolved. A pending learner
    // and both lists of a joint change mean Raft still has work to do.
    assert(owner.Finish(action, before, missing) == Review::kInspect);
    auto waiting = before;
    waiting.view.target = after.view.voters.peers;
    assert(owner.Finish(action, waiting, missing) == Review::kWait);
    auto joint = after;
    joint.view.voters.old_peers = before.view.voters.peers;
    assert(owner.Finish(action, joint, missing) == Review::kWait);
    assert(owner.Pending());
  }
  {
    auto owner = run.Open();
    assert(owner.Intent()->view.configuration_index == before.view.configuration_index);
    auto behind = after;
    --behind.ready.back().applied;
    assert(owner.Finish(action, behind, missing) == Review::kWait);
    auto stale = after;
    stale.ready.back().book = backup::Hash("7");
    assert(owner.Finish(action, stale, missing) == Review::kInspect);
    assert(owner.Finish(action, after, {"stale", raft::LogPosition{2, 1}}) == Review::kInspect);
    const raft::LogPosition joint{before.view.term, before.view.applied + 1};
    assert(owner.Finish(action, after, {"joint", joint}) == Review::kInspect);
  }

  Evidence result = missing;
  if (!lost) result = {"final-entry", raft::LogPosition{after.view.term, after.view.configuration_index}};
  run.Finish(action, after, result);
  auto saved = run.Open().Result(action);
  assert(saved && saved->record == result.record && saved->change.has_value() == !lost);
}

void Exercise(const Run& run) {
  const auto a = Read("a", 2);
  const auto ab = Read("ab", 4);
  const auto abc = Read("abc", 6);
  const auto handoff = Read("abc", 7, true);
  const auto returned = Read("abc", 7);

  auto seed = a;
  seed.view.term = 2;
  seed.view.applied = 1;
  Reject<std::logic_error>([&] { run.Open().Begin(Action::kStartFirst, seed); });
  run.Begin(Action::kStartFirst, a);
  run.Finish(Action::kStartFirst, a, {"b-empty", {}});
  Promote(run, Action::kPromoteFirst, a, ab, true);
  run.Begin(Action::kStartSecond, ab);
  run.Finish(Action::kStartSecond, ab, {"c-empty", {}});
  Promote(run, Action::kPromoteSecond, ab, abc, false);

  run.Begin(Action::kStopSeed, abc);
  assert(run.Open().Finish(Action::kStopSeed, abc, {"no-election", {}}) == Review::kInspect);
  run.Finish(Action::kStopSeed, handoff, {"bc-quorum", {}});
  run.Begin(Action::kReturnSeed, handoff);
  assert(run.Open().Finish(Action::kReturnSeed, handoff, {"a-behind", {}}) == Review::kWait);
  run.Finish(Action::kReturnSeed, returned, {"a-back", {}});
  Reject<std::logic_error>([&] { run.Open().Begin(Action::kRelease, returned); });

  run.Begin(Action::kReconcile, returned);
  assert(run.Open().Finish(Action::kReconcile, returned, {"", {}}) == Review::kInspect);
  run.Finish(Action::kReconcile, returned, {"payments-and-fences", {}});
  run.Begin(Action::kRelease, returned);
  auto repeated = returned;
  repeated.ready[2] = repeated.ready[0];
  assert(run.Open().Finish(Action::kRelease, repeated, {"duplicate", {}}) == Review::kInspect);
  run.Finish(Action::kRelease, returned, {"routes-on-east", {}});
  auto released = run.Open();
  assert(released.Released() && !released.Pending());
  Reject<std::logic_error>([&] { released.Begin(Action::kRelease, returned); });
}

void Damaged(const Run& run) {
  // A missing release record can never bootstrap the controller again.
  const auto path = run.path / "recovery";
  auto owner = run.Open();
  fs::resize_file(path, fs::file_size(path) - 1);
  Reject<std::runtime_error>([&] { (void)owner.Released(); });
}

}  // namespace

int main(int argc, char** argv) {
  auto name = (std::filesystem::temp_directory_path() / "recovery-steps.XXXXXX").string();
  assert(mkdtemp(name.data()));
  if (argc == 2 && std::string_view(argv[1]) == "--power") {
    for (const auto fault : {Fault::kBefore, Fault::kAfter, Fault::kSync}) {
      auto run = Prepare(std::filesystem::path(name) / std::to_string(static_cast<int>(fault)));
      run.fault = fault;
      Exercise(run);
    }
    std::cout << "48 failed saves: 16 before rename, 16 after rename, 16 at sync\n";
  } else {
    assert(argc == 1);
    auto run = Prepare(name);
    Exercise(run);
    Damaged(run);
    drill::Reject<std::runtime_error>([&] { (void)run.Open(); });
  }
  std::filesystem::remove_all(name);
}
