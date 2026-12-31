// Give C and C++ the same recovery decision. Refuse the first image in
// C++, build in C and resume across both hosts with the archive gone.
#include <cassert>
#include <fstream>
#include <thread>

#include "quorumkit/raft/seed.hpp"

extern "C" void seed_book(const quorumkit_raft_seed_options*, quorumkit_raft_seed_mode, bool);

namespace {

namespace fs = std::filesystem;
namespace raft = quorumkit::raft;
const std::string kBook{2, 41, 7, 7, 42, 2, 9};
using raft::RestoreSeed;
using raft::SeedCheck;
using raft::SeedMode;

template <class Error, class Action>
void Reject(Action action) {
  try {
    action();
    assert(false);
  } catch (const Error&) {
  }
}

void Run(const fs::path& root) {
  assert(!fs::exists(root / "site"));
  const auto path = root / "restore";
  std::array<uint8_t, 64> decision;
  std::ifstream input(root / "ticket", std::ios::binary);
  assert(input.read(reinterpret_cast<char*>(decision.data()), decision.size()) && input.peek() == EOF);

  const raft::SeedOptions options{path, "alice", 5, decision, "fees-east", "a", "receipts/1", 256 << 20, 1 << 20};
  const quorumkit_raft_seed_options native{
      path.c_str(), "alice", 5, {decision.data(), decision.size()}, "fees-east", "a", "receipts/1", 256 << 20, 1 << 20};
  quorumkit_raft_seed* handle = nullptr;
  quorumkit_raft_bytes bytes{};
  assert(quorumkit_raft_seed_open(&native, &handle, &bytes) == QUORUMKIT_RAFT_SEED_OK);
  std::thread other([&] {
    assert(quorumkit_raft_seed_reopen(handle, QUORUMKIT_RAFT_SEED_CREATE, &bytes) == QUORUMKIT_RAFT_SEED_INVALID);
  });
  other.join();
  quorumkit_raft_seed_close(handle);

  Reject<std::runtime_error>([&] { (void)RestoreSeed(options, SeedMode::kCreate, [](auto, auto) { return false; }); });
  assert(!fs::exists(path / "import"));
  seed_book(&native, QUORUMKIT_RAFT_SEED_CREATE, false);
  assert(!fs::exists(path / "seed"));

  const auto verify = [](SeedCheck, std::string_view state) { return state == kBook; };
  auto wrong = options;
  wrong.decision.back() ^= 1;
  Reject<std::runtime_error>([&] { (void)RestoreSeed(wrong, SeedMode::kResume, verify); });
  Reject<std::runtime_error>([&] { (void)RestoreSeed(options, SeedMode::kCreate, verify); });
  Reject<std::domain_error>([&] {
    (void)RestoreSeed(options, SeedMode::kResume, [](SeedCheck step, std::string_view) {
      if (step == SeedCheck::kReopened) throw std::domain_error("Cannot read saved results");
      return true;
    });
  });
  assert(!fs::exists(path / "seed"));

  const auto cut = RestoreSeed(options, SeedMode::kResume, verify);
  seed_book(&native, QUORUMKIT_RAFT_SEED_RESUME, true);
  fs::remove_all(path);
  assert(cut.source.group == "fees" && cut.source.position.term == 8 && cut.source.position.index == 21);
  assert(cut.target.group == "fees-east" && cut.target.position.term == 2 && cut.target.position.index == 1);
}

}  // namespace

int main(int argc, char** argv) {
  assert(argc == 2);
  Run(argv[1]);
}
