// Stop the importer on both sides of each workspace sync. Even a crash
// between rename and sync must leave a single seed or a closed target.
#include <cstdlib>
#include <iostream>

#include "child_process.hpp"
#include "recovery_book.hpp"
#include "seed.hpp"

namespace {

using namespace drill;
using recovery::Claim;
using recovery::Seed;
const recovery::SeedRequest kRequest{"fees-east", "a", "receipts/1", kBudget};

void Import(Claim owner, Seed::Mode mode) {
  Seed seed(std::move(owner), kRequest);
  CheckSource(seed.Source());
  seed.Begin(mode);
  seed.Build();
  assert(seed.Reopen() == kBook);
  const auto receipt = seed.Publish();
  assert(receipt.source.index == 21 && receipt.source.term == 8);
  assert(receipt.target.index == 1 && receipt.target.term == 2);
}

void Child(const fs::path& path, const char* directory, const char* number, const char* side) {
  const auto root = path.parent_path();
  auto site = backup::Directory(root / "site");
  const auto decision = Decision(root);
  assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", directory, 1) == 0);
  assert(setenv("QUORUMKIT_PREFIX_SYNC", number, 1) == 0);
  if (std::string_view(side) == "after") assert(setenv("QUORUMKIT_AFTER_SYNC", "1", 1) == 0);

  auto worker = Claim::Create(path, decision, kBudget);
  worker.Download(kKey, *site, kBudget, Wait(), CheckSource);
  Import(std::move(worker), Seed::Mode::kCreate);
  assert(false);  // The chosen sync must end the child.
}

void Interrupt(const char* program, const fs::path& root, bool voter, unsigned number, const char* side) {
  const auto path = Private(root / "workspace");
  const auto directory = voter ? path / "building/quorumkit" : path;
  quorumkit::braft::test::RunChild(program, {path.string(), directory.string(), std::to_string(number), side});

  // On a real power loss the name can also roll back. The child gives
  // us the visible side of each rename. seed.cpp checks the other name.
  const auto ticket = Decision(root).Issue(path);
  assert(fs::exists(path / "approved"));
  assert(fs::exists(path / "verified") == (voter || number >= 2));
  assert(fs::exists(path / "import") == (voter || number >= 4));
  assert(fs::exists(path / "starting") == (voter || number >= 6));
  assert(fs::exists(path / "reopened") == (!voter && number >= 7));
  assert(fs::exists(path / "seed") == (!voter && number >= 8));
  assert(fs::exists(path / "published") == (!voter && number >= 9));

  // A started create without a complete voter is ambiguous. The first
  // two voter syncs precede log_meta. A new owner cannot create again.
  const bool closed = voter ? number <= 2 : number == 6;
  for (int attempt = 0; attempt < 2; ++attempt) {
    auto owner = Claim::Resume(path, ticket);
    if (closed) {
      Reject<std::runtime_error>([&] { Import(std::move(owner), Seed::Mode::kResume); });
      assert(!fs::exists(path / "seed") && !fs::exists(path / "building/quorumkit/log/log_meta"));
      continue;
    }

    if (!fs::exists(path / "verified")) {
      auto site = backup::Directory(root / "site");
      owner.Download(kKey, *site, kBudget, Wait(), CheckSource);
    }
    const auto mode = fs::exists(path / "import") ? Seed::Mode::kResume : Seed::Mode::kCreate;
    Import(std::move(owner), mode);
    assert(!fs::exists(path / "building") && fs::exists(path / "seed/quorumkit/image"));
  }
  fs::remove_all(path);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 5) {
    Child(argv[1], argv[2], argv[3], argv[4]);
    return 1;
  }
  assert(argc == 1);
  auto name = (std::filesystem::temp_directory_path() / "seed-power.XXXXXX").string();
  assert(mkdtemp(name.data()));
  const std::filesystem::path root(name);
  drill::Approve(root);

  for (const auto* side : {"before", "after"}) {
    // Approval, verified book, confirmed read, import, mkdir, starting,
    // reopen, rename and receipt. The voter syncs its root four times.
    for (unsigned i = 1; i <= 9; ++i) Interrupt(argv[0], root, false, i, side);
    for (unsigned i = 1; i <= 4; ++i) Interrupt(argv[0], root, true, i, side);
  }
  std::cout << "26 interrupted imports: 20 reopened, 6 closed for review\n";
  std::filesystem::remove_all(root);
}
