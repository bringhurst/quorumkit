#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include "notebook.hpp"
#include "reference.hpp"
#include "watch.hpp"

extern char** environ;

namespace quorumkit::paxos::test {
namespace {

// B dies between saving a new promise and voting again for Steve.
// How many ballots can we find on disk? Kill a real writer after each
// operation. A rename decides which promise and votes we should see.
// See Paxos Made Simple, sections 2.5 and 3.
using quorumkit::test::Call;
using quorumkit::test::Fault;
using quorumkit::test::watch;
namespace fs = std::filesystem;

const Options kFees{"fees", 0, {1, 1, 1}, "till/1"};
constexpr int kPowerOff = 37;

enum class Task { kCreate, kOpen, kVote, kTakeover, kCheckpoint };
enum class Cut { kDie, kTear, kError, kZero, kInterrupt, kShort };

std::vector<Call> Calls(Task task) {
  using enum Call;
  const std::vector<Call> publish{kRemove, kWrite, kFileSync, kPublish, kDirectorySync};
  std::vector<Call> steps;
  if (task == Task::kOpen || task == Task::kCreate) {
    steps.push_back(kDirectorySync);
  }
  if (task == Task::kOpen) {
    return steps;
  }

  if (task == Task::kCreate || task == Task::kCheckpoint) {
    steps.insert(steps.end(), {kRemove, kWrite, kFileSync, kRemove, kFileSync, kDirectorySync});
    steps.insert(steps.end(), publish.begin(), publish.end());
    if (task == Task::kCheckpoint) {
      steps.insert(steps.end(), {kRemove, kRemove});
    }
    return steps;
  }

  steps.push_back(kTruncate);
  for (int i = 0; i < (task == Task::kTakeover ? 2 : 1); ++i) {
    steps.insert(steps.end(), {kAppend, kFileSync});
    steps.insert(steps.end(), publish.begin(), publish.end());
  }
  return steps;
}

struct Trial {
  std::vector<Call> steps;
  size_t index;
  Cut cut;
  size_t next = 0;
  bool hit = false;
};

Trial trial;

Fault Before(Call call) {
  assert(trial.steps.at(trial.next) == call);
  if (trial.next != trial.index || trial.hit) {
    ++trial.next;
    return Fault::kNone;
  }

  trial.hit = true;
  switch (trial.cut) {
    case Cut::kDie:
      return Fault::kNone;
    case Cut::kError:
      return Fault::kFail;
    case Cut::kZero:
      return Fault::kZero;
    case Cut::kInterrupt:
      return Fault::kInterrupt;
    case Cut::kTear:
    case Cut::kShort:
      return Fault::kShort;
  }
  std::abort();
}

void After(Call) {
  if (trial.hit && (trial.cut == Cut::kDie || trial.cut == Cut::kTear)) {
    _exit(kPowerOff);
  }
}

void Write(const fs::path& home, Task task) {
  DirectoryJournal disk(home);
  std::optional<Driver> b;
  if (task != Task::kCreate && task != Task::kOpen) {
    b.emplace(Driver::Create(kFees, disk));
    (void)b->Prepare();
    (void)b->Submit("Steve");
    (void)b->BeginReadBarrier();
    (void)b->Submit("");

    if (task == Task::kTakeover) {
      b.reset();
      b.emplace(Driver::Reopen(kFees, disk));
    }

    // Unpublished debris from an earlier attempt can survive a crash.
    std::ofstream(home / "segment.0", std::ios::app) << "partial vote";
    std::ofstream(home / "next") << "partial cursor";
  }

  watch = {Before, After};
  try {
    switch (task) {
      case Task::kCreate:
        b.emplace(Driver::Create(kFees, disk));
        break;
      case Task::kOpen:
        b.emplace(Driver::Reopen(kFees, disk));
        break;
      case Task::kVote:
        assert(b->Submit("Bob").ready.at(0).slot == 4);
        break;
      case Task::kTakeover:
        assert(b->Prepare().ready.size() == 3);
        break;
      case Task::kCheckpoint:
        b->SaveCheckpoint({1, "Alice"});
        break;
    }
    assert(trial.cut == Cut::kInterrupt || trial.cut == Cut::kShort);
    assert(trial.next == trial.steps.size());
    assert(watch.synced == watch.written);
  } catch (const std::system_error& error) {
    assert(trial.cut == Cut::kError || trial.cut == Cut::kZero);
    assert(error.code() == std::errc::io_error || error.code() == std::errc::no_space_on_device);
    if (b) {
      Reject<Stopped>([&] { (void)b->GetStatus(); });
      Reject<Stopped>([&] { (void)b->Retry(); });
    }
  }
  assert(trial.hit);
  watch = {};
}

void Check(const fs::path& home, Task task, size_t publications) {
  DirectoryJournal disk(home);
  if (task == Task::kCreate && !publications) {
    Reject<std::runtime_error>([&] { (void)Driver::Reopen(kFees, disk); });
    return;
  }

  const auto saved = Reference::Recover(kFees, disk.Load().value());
  auto b = Driver::Reopen(kFees, disk);
  if (task == Task::kCreate || task == Task::kOpen) {
    assert(saved.generation == 1 && !saved.promised && saved.accepted.empty());
    assert(b.GetStatus().promised == 0);
    return;
  }

  const bool installed = task == Task::kCheckpoint && publications == 1;
  const bool voted = task == Task::kVote && publications == 1;
  const bool prepared = task == Task::kTakeover && publications > 0;
  const Ballot ballot = publications == 2 ? 2 : 1;
  assert(saved.generation == 5 + publications);
  assert(saved.promised == (prepared ? 2 : 1));
  assert(saved.copy.cut == (installed ? 1 : 0));
  assert(saved.state == (installed ? "Alice" : ""));

  Votes expected{{2, {ballot, {std::nullopt, 1}}}, {3, {ballot, {""}}}};
  if (!installed) {
    expected[1] = {ballot, {"Steve"}};
  }
  if (voted) {
    expected[4] = {ballot, {"Bob"}};
  }
  assert(saved.accepted == expected);

  assert(b.GetStatus().promised == saved.promised && b.GetStatus().cut == saved.copy.cut);
  const auto replay = b.Prepare();
  assert(b.GetStatus().ballot == saved.promised + 1);
  assert(replay.ready.size() == expected.size());
  for (const auto& entry : replay.ready) {
    const auto& wanted = expected.at(entry.slot).value;
    assert(entry.command == wanted.command);
    assert((entry.barrier ? entry.barrier->ballot : 0) == wanted.origin);
  }
}

// A new process starts with its own Lean runtime. _exit skips every
// destructor, including the one that would release the directory lock.
void Crash(char* program, std::string& home, Task task) {
  auto action = std::to_string(static_cast<int>(task));
  auto index = std::to_string(trial.index);
  auto cut = std::to_string(static_cast<int>(trial.cut));
  char* args[] = {program, home.data(), action.data(), index.data(), cut.data(), nullptr};

  pid_t child;
  assert(posix_spawn(&child, program, nullptr, nullptr, args, environ) == 0);
  int status;
  assert(waitpid(child, &status, 0) == child);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == kPowerOff);
}

void Run(char* program, Task task, size_t index, Cut cut) {
  auto home = (fs::temp_directory_path() / "qk-power.XXXXXX").string();
  assert(mkdtemp(home.data()));
  if (task == Task::kOpen) {
    DirectoryJournal disk(home);
    (void)Driver::Create(kFees, disk);
  }

  trial = {Calls(task), index, cut};
  size_t completed = index;
  if (cut == Cut::kDie || cut == Cut::kTear) {
    Crash(program, home, task);
    ++completed;
  } else {
    Write(home, task);
    if (cut == Cut::kShort || cut == Cut::kInterrupt) {
      completed = trial.steps.size();
    }
  }

  const auto end = trial.steps.begin() + completed;
  Check(home, task, std::count(trial.steps.begin(), end, Call::kPublish));
  fs::remove_all(home);
}

void Cuts(char* program) {
  size_t boundaries = 0;
  size_t writes = 0;
  for (const auto task : {Task::kCreate, Task::kOpen, Task::kVote, Task::kTakeover, Task::kCheckpoint}) {
    const auto steps = Calls(task);
    for (size_t i = 0; i < steps.size(); ++i) {
      Run(program, task, i, Cut::kDie);
      Run(program, task, i, Cut::kError);
      ++boundaries;

      if (steps[i] == Call::kWrite || steps[i] == Call::kAppend) {
        for (auto cut : {Cut::kTear, Cut::kShort, Cut::kZero, Cut::kInterrupt}) {
          Run(program, task, i, cut);
        }
        ++writes;
      }
    }
  }
  std::cout << "Crash and failure points: " << boundaries << "\nWrite sites: " << writes << '\n';
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main(int argc, char** argv) {
  using namespace quorumkit::paxos::test;
  if (argc == 1) {
    Cuts(argv[0]);
    return 0;
  }

  assert(argc == 5);
  const Task task = static_cast<Task>(std::stoi(argv[2]));
  trial = {Calls(task), std::stoul(argv[3]), static_cast<Cut>(std::stoi(argv[4]))};
  Write(argv[1], task);
  return 1;
}
