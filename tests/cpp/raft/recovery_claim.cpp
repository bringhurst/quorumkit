// Alice and Bob received the same archive address. Only Alice holds
// the decision to restore it. Lose her reply and try a different book,
// a different first voter and a different controller generation.
#include <cstdlib>
#include <fstream>

#include "recovery_book.hpp"

namespace {

using namespace drill;
using recovery::Claim;

void WrongDecision(const fs::path& path, const recovery::Approval& approved) {
  const auto refused = [&](auto change) {
    auto wrong = approved;
    change(wrong);
    Reject<std::invalid_argument>([&] { (void)Claim::Create(path, wrong, kBudget); });
    assert(fs::is_empty(path));
  };
  refused([](auto& request) { request.fences.clear(); });
  refused([](auto& request) { request.losses.clear(); });
  refused([](auto& request) { request.authorization.clear(); });
  refused([](auto& request) { request.owner.clear(); });
  refused([](auto& request) { request.generation = 0; });
  refused([](auto& request) { request.instance = request.source.plan.source.instance; });
  refused([](auto& request) { request.group = request.source.plan.source.group; });
  refused([](auto& request) { request.roster[2] = request.roster[1]; });
  refused([](auto& request) { request.roster.clear(); });
  refused([](auto& request) { request.source.plan.cut = backup::CheckpointCut{21, 1, {}}; });
  Reject<backup::InsufficientSpace>([&] { (void)Claim::Create(path, approved, {1, 1}); });
  assert(fs::is_empty(path));
}

void LostReply(const fs::path& path, const recovery::Approval& approved) {
  const auto ticket = approved.Issue(path);
  {
    const auto first = Claim::Create(path, approved, kBudget);
    assert(first.Authority().decision == ticket.decision);
    Reject<std::system_error>([&] { (void)Claim::Resume(path, ticket); });
    Reject<std::system_error>([&] { (void)Claim::Create(path, approved, kBudget); });
  }
  Reject<std::runtime_error>([&] { (void)Claim::Create(path, approved, kBudget); });

  auto stranger = ticket;
  stranger.owner = "bob";
  Reject<std::invalid_argument>([&] { (void)Claim::Resume(path, stranger); });
  stranger = ticket;
  ++stranger.generation;
  Reject<std::invalid_argument>([&] { (void)Claim::Resume(path, stranger); });
  auto other = approved;
  std::swap(other.roster[0], other.roster[1]);
  Reject<std::runtime_error>([&] { (void)Claim::Resume(path, other.Issue(path)); });
  other = approved;
  other.source.plan.manifest.front() ^= 1;
  Reject<std::runtime_error>([&] { (void)Claim::Resume(path, other.Issue(path)); });

  const auto clone = Private(path.parent_path() / "clone");
  fs::copy_file(path / "approved", clone / "approved");
  Reject<std::runtime_error>([&] { (void)Claim::Resume(clone, ticket); });
  const auto original = Claim::Resume(path, ticket);
  assert(original.Decision().roster == approved.roster && original.Decision().source.plan.Through() == 21);
  Reject<std::runtime_error>([&] { (void)original.Verified(); });
}

void Download(const fs::path& root, const fs::path& path, const recovery::Ticket& ticket) {
  auto site = backup::Directory(root / "site");
  {
    auto worker = Claim::Resume(path, ticket);
    Reject<backup::InsufficientSpace>([&] { worker.Download(kKey, *site, {1, 1}, Wait(), CheckSource); });
    auto wrong = kExample;
    wrong.back() ^= 1;
    Reject<std::runtime_error>([&] { worker.Download({"fixture", wrong}, *site, kBudget, Wait(), CheckSource); });
    Reject<std::runtime_error>([&] {
      worker.Download(kKey, *site, kBudget, Wait(), [](const auto&) { throw std::runtime_error("Missing results"); });
    });
    assert(!fs::exists(path / "verified"));
    worker.Download(kKey, *site, kBudget, Wait(), CheckSource);
  }
  fs::remove_all(root / "site");
  fs::remove_all(root / "receipts");

  // A lost verification reply reopens the same private bytes. No remote
  // call can succeed now. No voter has been created yet.
  auto owner = Claim::Resume(path, ticket);
  owner.Download(kKey, *site, kBudget, Wait(), CheckSource);
  CheckSource(owner.Verified().view);
  assert(!fs::exists(path / "seed") && !fs::exists(path / "building"));

  std::fstream file(path / "verified", std::ios::binary | std::ios::in | std::ios::out);
  file.exceptions(std::ios::failbit | std::ios::badbit);
  file.seekg(-1, std::ios::end);
  const int last = file.get();
  file.seekp(-1, std::ios::end);
  file.put(static_cast<char>(last ^ 1));
  file.close();
  Reject<std::runtime_error>([&] { (void)owner.Verified(); });
  Reject<std::runtime_error>([&] { owner.Download(kKey, *site, kBudget, Wait(), CheckSource); });
  fs::remove(path / "approved");
  Reject<std::runtime_error>([&] { owner.Check(); });
}

}  // namespace

int main() {
  auto name = (fs::temp_directory_path() / "recovery-claim.XXXXXX").string();
  assert(mkdtemp(name.data()));
  const std::filesystem::path root(name);
  const auto decision = drill::Approve(root);
  const auto workspace = drill::Private(root / "restore");
  WrongDecision(workspace, decision);
  LostReply(workspace, decision);
  Download(root, workspace, decision.Issue(workspace));
  std::filesystem::remove_all(root);
}
