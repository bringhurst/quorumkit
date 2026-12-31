// A held the book through slot 1 while the voter saved slot 2. Publish
// the second job first. Shut down the voter, remove the queue and check
// both receipts from the destination and an independent inventory.
#include <unistd.h>

#include <array>
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>

#include "checkpoint.hpp"

namespace {

namespace fs = std::filesystem;
namespace backup = quorumkit::backup;
namespace paxos = quorumkit::paxos;
using namespace std::chrono_literals;

constexpr auto kInstance = "district-2026";
constexpr backup::Budget kBudget{128 << 20, 1 << 20};
const backup::Source kFirst{kInstance, "opening", "fees", "fees/1", 1};
const backup::Source kNext{kInstance, "later", "fees", "fees/1", 2};
const std::string kSeven{41, 7, 7};
const std::string kNine{41, 7, 7, 42, 2, 9};
constexpr std::array<unsigned char, 32> kKeyBytes{1, 2, 3};
const backup::Protection kKey{"fixture", kKeyBytes};

backup::Deadline Wait() { return {backup::Deadline::Clock::now() + 30s}; }

void Check(const paxos::SavedBook& book) {
  if (book.results_from != 1 || (book.cut != 1 && book.cut != 2) || book.state != (book.cut == 1 ? kSeven : kNine)) {
    throw std::runtime_error("Missing payment or changed saved result");
  }
}

template <class Failure, class Action>
void Reject(Action action) {
  try {
    action();
    assert(false);
  } catch (const Failure&) {
  }
}

fs::path Private(const fs::path& path) {
  assert(fs::create_directories(path));
  fs::permissions(path, fs::perms::owner_all);
  return path;
}

std::string Read(const char* name) {
  std::ifstream file(name, std::ios::binary);
  assert(file);
  return std::string(std::istreambuf_iterator<char>(file), {});
}

// A Java caller can leave the exact application records in two files.
// Compare them with the two native selections before using their bytes.
template <class Group>
void Detach(const fs::path& spool, const Group& group, const backup::CheckpointArchive& worker, bool exchanged) {
  auto opening = worker.Reserve(spool, kFirst, kBudget);
  Reject<std::system_error>([&] { (void)worker.Reserve(spool, kNext, kBudget); });
  paxos::MemoryJournal store;
  auto voter = paxos::Driver::Create(group, store);
  (void)voter.Prepare();
  assert(voter.Submit(std::string{41, 7}).ready.at(0).slot == 1);
  voter.SaveCheckpoint({1, kSeven});
  auto selected = voter.PinCheckpoint(1);
  assert(selected);
  assert(voter.Submit(std::string{42, 2}).ready.at(0).slot == 2);
  voter.SaveCheckpoint({2, kNine});

  auto bytes = selected->Encode(kInstance, 1);
  selected.reset();
  if (exchanged) {
    const auto from = Read("first");
    assert(bytes == from);
    bytes = from;
  }
  opening.Finish(bytes, Check);
  Reject<std::logic_error>([&] { opening.Finish(bytes, Check); });
  Reject<std::system_error>([&] { (void)worker.Reserve(spool, kFirst, kBudget); });
  auto later = worker.Reserve(spool, kNext, kBudget);
  bytes = voter.PinCheckpoint(2)->Encode(kInstance, 1);
  if (exchanged) {
    const auto from = Read("second");
    assert(bytes == from);
    bytes = from;
  }
  later.Finish(bytes, Check);

  // A damaged record and a valid book with incomplete retry coverage
  // must both fail before the queue marks the job ready.
  auto bad = kNext;
  bad.job = "rejected";
  Reject<std::runtime_error>(
      [&] { worker.Reserve(spool, bad, kBudget).Finish(voter.PinCheckpoint()->Encode(kInstance, 2), Check); });
  bytes.back() ^= 1;
  Reject<std::invalid_argument>([&] { worker.Reserve(spool, bad, kBudget).Finish(bytes, Check); });
  assert(!fs::exists(spool / bad.job / "ready"));
}

template <class Group>
void Run(const fs::path& root, const Group& group, bool exchanged) {
  const auto spool = Private(root / "spool");
  const auto site = Private(root / "site");
  const auto inventory = Private(root / "inventory");
  const backup::CheckpointArchive worker(group);
  const backup::Inventory owner{inventory, "west", kInstance, worker.Enrollment()};
  Reject<std::system_error>([&] { (void)worker.Reserve(spool, kFirst, {1024, 1}); });
  Detach(spool, group, worker, exchanged);

  {
    auto destination = backup::Directory(site);
    const backup::Target west{"west", *destination, kBudget};
    const auto first = worker.Prepare(spool, kFirst, kBudget, 1000, kKey, Wait());
    const auto next = worker.Prepare(spool, kNext, kBudget, 2000, kKey, Wait());
    assert(first.Through() == 1 && next.Through() == 2);
    assert(worker.Prepare(spool, kNext, kBudget, 2000, kKey, Wait()).manifest == next.manifest);
    backup::Upload(spool, next, kKey, west, Wait());
    Reject<std::runtime_error>([&] {
      (void)worker.Confirm(owner, next, kKey, *destination, Wait(),
                           [](const auto&) { throw std::runtime_error("Application refused the state"); });
    });
    assert(!owner.Find("later"));
    const auto receipt = worker.Confirm(owner, next, kKey, *destination, Wait(), Check);
    assert(receipt.confirmed_ms == worker.Confirm(owner, next, kKey, *destination, Wait(), Check).confirmed_ms);
    backup::Upload(spool, first, kKey, west, Wait());
    assert(worker.Confirm(owner, first, kKey, *destination, Wait(), Check).plan.Through() == 1);
  }
  fs::remove_all(spool);

  auto recovered = backup::Directory(site);
  const auto latest = owner.Latest("fees");
  assert(latest && latest->plan.Through() == 2);
  const auto book = worker.Verify(latest->plan, kKey, *recovered, Wait(), Check);
  assert(book.state == kNine && book.results_from == 1);
  assert(worker.Verify(owner.Find("opening")->plan, kKey, *recovered, Wait(), Check).state == kSeven);
  if (exchanged) {
    std::ofstream out("offline", std::ios::binary);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out << book.state;
    out.close();
  }

  // Reusing an instance string cannot turn these slots into Raft indexes
  // or move them to a different set of voters.
  const backup::Inventory raft{inventory, "west", kInstance};
  Reject<std::runtime_error>([&] { (void)raft.Latest("fees"); });
  Reject<std::invalid_argument>([&] { (void)backup::Verify(latest->plan, kKey, *recovered, Wait()); });
  const backup::CheckpointArchive other(paxos::Options{"fees", 0, {3, 2, 2}, "fees/1"});
  const backup::Inventory foreign{inventory, "west", kInstance, other.Enrollment()};
  Reject<std::runtime_error>([&] { (void)foreign.Find("later"); });
  Reject<std::invalid_argument>([&] { (void)other.Verify(latest->plan, kKey, *recovered, Wait(), Check); });
  auto changed = latest->plan;
  std::get<backup::CheckpointCut>(changed.cut).results_from = 2;
  Reject<std::runtime_error>([&] { (void)worker.Verify(changed, kKey, *recovered, Wait(), Check); });
}

}  // namespace

int main(int argc, char** argv) {
  auto name = (fs::temp_directory_path() / "paxos-archive.XXXXXX").string();
  assert(mkdtemp(name.data()));
  const bool both = argc == 1;
  assert(both || (argc == 2 && (std::string_view(argv[1]) == "fees" || std::string_view(argv[1]) == "fees-sets")));
  if (both || std::string_view(argv[1]) == "fees") {
    Run(fs::path(name) / "counts", paxos::Options{"fees", 0, {1, 1, 1}, "fees/1"}, !both);
  }
  if (both || std::string_view(argv[1]) == "fees-sets") {
    Run(fs::path(name) / "sets", paxos::FamilyOptions{"fees", 0, 1, {1}, {1}, "fees/1"}, !both);
  }
  fs::remove_all(name);
}
