// Send the same fee book to a worker through the installed C++ client.
#include "quorumkit/raft/backup.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <string_view>

#include "backup_book.h"
#include "quorumkit/raft/seed.hpp"

namespace {

using namespace std::chrono_literals;
using quorumkit::raft::Peer;

int Seed(const std::filesystem::path& root) {
  namespace raft = quorumkit::raft;
  raft::SeedOptions request{root / "restore", "alice", 5, {}, "fees-east", "a", "receipts/1", 256 << 20, 1 << 20};
  Ticket((root / "ticket").c_str(), request.decision.data());
  const auto receipt = raft::RestoreSeed(request, raft::SeedMode::kCreate, [](raft::SeedCheck, std::string_view book) {
    return Original(book.data(), book.size());
  });
  const auto& [source, target] = receipt;
  std::cout << source.group << ' ' << source.position.term << ' ' << source.position.index << ' ' << target.group << ' '
            << target.position.term << ' ' << target.position.index << std::endl;
  return 0;
}

int Learn(char** args) {
  Book book{};
  auto prepare = [&](auto image) {
    assert(!book.bytes[0] && image.position.index == 1 && Original(image.data.data(), image.data.size()));
    return [&, saved = std::move(image.data)] { std::copy(saved.begin(), saved.end(), book.bytes); };
  };
  auto peer = Peer::JoinAsLearner({"fees-east", args[2], args[3], [](auto) { assert(false); }, prepare, "receipts/1"});
  peer.Connect(args[4], 9000ms);
  while (peer.GetStatus().applied < 6) peer.Step();
  assert(Original(book.bytes, 7));
  std::cout << "Ready " << Charge(&book, 42, 2) << std::endl;
  while (std::filesystem::exists(args[5])) peer.Step(50ms);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 6 && std::string_view(argv[1]) == "learn") return Learn(argv);
  assert(argc == 3);
  if (std::string_view(argv[1]) == "seed") return Seed(argv[2]);
  if (std::string_view(argv[1]) == "read") return ReadBook();
  assert(std::string_view(argv[1]) == "write");
  const std::filesystem::path root(argv[2]);
  using quorumkit::raft::Backup;
  using quorumkit::raft::Peer;
  Backup job({root / "queue", "registry-2026", "morning", "fees", "receipts/1", 3, 256 << 20, 64 << 20});
  {
    Book book{};
    auto apply = [&](auto entry) {
      assert(entry.data.size() == 2);
      assert(Charge(&book, entry.data[0], entry.data[1]) > 0);
    };
    auto prepare = [&](auto image) {
      assert(image.data.size() == 7);
      return [&, data = std::move(image.data)] { std::copy(data.begin(), data.end(), book.bytes); };
    };
    auto voter = Peer::Create({"fees", "a", root / "voter", apply, prepare, "receipts/1"}, {"a"}, 0);
    const auto now = voter.GetStatus().deadline_ms;
    voter.Tick(now);
    const auto term = voter.GetStatus().term;
    (void)voter.Propose(term, "\x29\x07", now);
    const auto second = voter.Propose(term, "\x2a\x02", now);
    voter.Snapshot({reinterpret_cast<const char*>(book.bytes), 7}, now);
    const auto selected = job.Pin(voter);
    assert(selected && selected->index == second.index && selected->term == second.term);
  }
  job.Finish();
}
