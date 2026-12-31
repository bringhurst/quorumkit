// Which fee book can the worker save after the voter closes?
#include "quorumkit/raft/backup.hpp"

#include <filesystem>
#include <future>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  using quorumkit::raft::Backup;
  using quorumkit::raft::Peer;
  const std::filesystem::path root(argv[1]);
  const auto spool = root / "queue";

  // Reserve space on the worker. Allow 256 MiB for the queue and keep
  // another 64 MiB free on its volume for other writes.
  auto job = std::async(std::launch::async, [&] {
               return Backup(
                   {spool, "registry-2026", "morning", "fees", "test-sum/1", 2, 256 * 1024 * 1024, 64 * 1024 * 1024});
             }).get();

  int total = 0;
  auto apply = [&](auto entry) { total += std::stoi(entry.data); };
  auto prepare = [&](auto image) {
    const auto saved = std::stoi(image.data);
    return [&, saved] { total = saved; };
  };
  {
    auto a = Peer::Create({"fees", "a", root / "office", apply, prepare, "test-sum/1"}, {"a"}, 0);
    const auto now = a.GetStatus().deadline_ms;
    a.Tick(now);
    const auto term = a.GetStatus().term;
    const auto first = a.Propose(term, "7", now);
    a.Snapshot(std::to_string(total), now);
    const auto cut = job.Pin(a);
    if (!cut || cut->term != first.term || cut->index != first.index) return 1;
    std::cout << "Selected " << total << " at " << cut->index << '\n';

    const auto second = a.Propose(term, "2", now);
    a.Snapshot(std::to_string(total), now);
    std::cout << "Current " << total << " at " << second.index << '\n';
  }

  // No live voter or mutable book travels to the worker.
  std::async(std::launch::async, [copy = std::move(job)]() mutable { copy.Finish(); }).get();
  std::cout << "Local copy ready\n";
}
