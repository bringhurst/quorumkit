// The archive contains 9 at the old group's index 21. Interrupt each
// import step. A second attempt must find the same new opening entry,
// even when the first caller never received its seed receipt.
#include "seed.hpp"

#include <cstdlib>
#include <fstream>
#include <iterator>

#include "recovery_book.hpp"

namespace {

using namespace drill;
using recovery::Claim;
using recovery::Seed;
using recovery::SeedRequest;
using recovery::Ticket;

const SeedRequest kRequest{"fees-east", "a", "receipts/1", kBudget};

std::string Read(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  assert(input);
  return std::string(std::istreambuf_iterator<char>(input), {});
}

Ticket Prepare(const fs::path& root, const fs::path& path) {
  auto approved = Approve(root);
  const auto ticket = approved.Issue(path);
  auto site = backup::Directory(root / "site");
  auto worker = Claim::Create(path, approved, kBudget);
  worker.Download(kKey, *site, kBudget, Wait(), CheckSource);
  fs::remove_all(root / "site");
  return ticket;
}

void Complete(const fs::path& path, const Ticket& ticket) {
  Seed seed(Claim::Resume(path, ticket), kRequest);
  CheckSource(seed.Source());
  seed.Begin(Seed::Mode::kResume);
  seed.Build();
  assert(seed.Reopen() == kBook);
  const auto receipt = seed.Publish();
  assert(receipt.source_group == "fees" && receipt.source.term == 8 && receipt.source.index == 21);
  assert(receipt.target_group == "fees-east" && receipt.target.term == 2 && receipt.target.index == 1);
  Reject<std::logic_error>([&] { (void)seed.Publish(); });
  assert(!fs::exists(path / "building"));
  assert(fs::is_regular_file(path / "published"));
}

void Restart(const fs::path& path) {
  // Ordinary reopen has no access to the old group or recovery ticket.
  raft::peer::Endpoint voter({"fees-east", "a", {}}, {}, path / "seed", false, "receipts/1", 0);
  const auto* saved = voter.Pending();
  assert(saved && saved->State() == kBook);
  assert(saved->snapshot.voters.peers == std::vector<std::string>{"a"});
  assert(saved->snapshot.voters.old_peers.empty());
  assert(saved->snapshot.position.index == 1 && saved->snapshot.position.term == 2);
  assert(voter.Prepared(0, saved->ticket).empty());
  const auto updates = voter.TakeUpdates();
  assert(updates.size() == 1 && updates.front().kind == raft::peer::Update::Kind::kSnapshot);
  assert(!voter.driver().Tick(voter.driver().NextDeadline().value()));
  raft::ReplicaView view;
  assert(!voter.driver().GetView(view) && view.leader_ready && view.term == 3);
  assert(view.applied == 2 && view.committed == 2 && voter.TakeUpdates().empty());
}

void Resume(const fs::path& root) {
  const auto path = Private(root / "restore");
  const auto ticket = Prepare(root, path);
  for (auto field : {&SeedRequest::group, &SeedRequest::peer, &SeedRequest::format}) {
    auto wrong = kRequest;
    wrong.*field = "wrong";
    Reject<std::invalid_argument>([&] { Seed seed(Claim::Resume(path, ticket), wrong); });
  }
  assert(!fs::exists(path / "import"));
  {
    Seed seed(Claim::Resume(path, ticket), kRequest);
    Reject<std::runtime_error>([&] { seed.Begin(Seed::Mode::kResume); });
    Reject<std::logic_error>([&] { seed.Begin(Seed::Mode::kCreate); });
  }
  {
    Seed seed(Claim::Resume(path, ticket), kRequest);
    CheckSource(seed.Source());
    seed.Begin(Seed::Mode::kCreate);
  }
  assert(fs::exists(path / "import") && !fs::exists(path / "building"));
  {
    Seed seed(Claim::Resume(path, ticket), kRequest);
    seed.Begin(Seed::Mode::kResume);
    seed.Build();
  }
  const auto image = Read(path / "building/quorumkit/image");
  {
    Seed seed(Claim::Resume(path, ticket), kRequest);
    seed.Begin(Seed::Mode::kResume);
    seed.Build();
    assert(seed.Reopen() == kBook);
    // The host declines the candidate. Dropping it cannot release a voter.
  }
  assert(!fs::exists(path / "seed") && !fs::exists(path / "reopened"));
  Complete(path, ticket);
  const auto receipt = Read(path / "published");

  // Both names are possible after an interrupted rename. In each case
  // the closed copy and the durable reopen marker must already agree.
  fs::remove(path / "published");
  fs::rename(path / "seed", path / "building");
  Complete(path, ticket);
  fs::remove(path / "published");
  Complete(path, ticket);
  Complete(path, ticket);
  assert(Read(path / "published") == receipt && Read(path / "seed/quorumkit/image") == image);
  Reject<std::runtime_error>([&] {
    Seed seed(Claim::Resume(path, ticket), kRequest);
    seed.Begin(Seed::Mode::kCreate);
  });
  Restart(path);
}

void Occupied(const fs::path& root) {
  const auto path = Private(root / "restore");
  const auto ticket = Prepare(root, path);
  const auto occupied = Private(path / "seed/quorumkit") / "retired.v1";
  std::ofstream(occupied) << "old voter";
  Reject<std::runtime_error>([&] {
    Seed seed(Claim::Resume(path, ticket), kRequest);
    seed.Begin(Seed::Mode::kCreate);
  });
  assert(Read(occupied) == "old voter" && !fs::exists(path / "import"));
}

void MissingStore(const fs::path& root) {
  const auto path = Private(root / "restore");
  const auto ticket = Prepare(root, path);
  {
    Seed seed(Claim::Resume(path, ticket), kRequest);
    seed.Begin(Seed::Mode::kCreate);
    seed.Build();
  }
  fs::remove_all(path / "building/quorumkit");
  Seed seed(Claim::Resume(path, ticket), kRequest);
  seed.Begin(Seed::Mode::kResume);
  Reject<std::runtime_error>([&] { seed.Build(); });
  assert(fs::is_empty(path / "building") && !fs::exists(path / "seed"));
}

void Stale(const fs::path& root) {
  const auto path = Private(root / "restore");
  const auto ticket = Prepare(root, path);
  Seed seed(Claim::Resume(path, ticket), kRequest);
  seed.Begin(Seed::Mode::kCreate);
  seed.Build();
  assert(seed.Reopen() == kBook);
  fs::remove(path / "approved");
  Reject<std::runtime_error>([&] { (void)seed.Publish(); });
  assert(!fs::exists(path / "seed") && !fs::exists(path / "published"));
}

}  // namespace

int main() {
  auto name = (std::filesystem::temp_directory_path() / "seed-book.XXXXXX").string();
  assert(mkdtemp(name.data()));
  const std::filesystem::path root(name);
  Resume(root / "lost");
  Occupied(root / "occupied");
  MissingStore(root / "missing");
  Stale(root / "stale");
  std::filesystem::remove_all(root);
}
