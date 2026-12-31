// Send the same fee book to a worker through the installed C++ client.
#include "quorumkit/raft/backup.hpp"

#include <filesystem>
#include <string_view>

#include "backup_book.h"

int main(int argc, char** argv) {
  assert(argc == 3);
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
