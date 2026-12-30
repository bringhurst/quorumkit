// A is sending the fee book at 7. A saves 9 and closes. Can a reader
// finish the old transfer? Use the same sequence on memory and files.
#include <unistd.h>

#include <array>
#include <cassert>
#include <cstdlib>
#include <filesystem>

#include "store.hpp"

namespace quorumkit::raft::peer {
namespace {

namespace fs = std::filesystem;

void CheckVote(const Storage& log) {
  TermVote saved;
  assert(!log.LoadTermVote(saved));
  assert(saved.term == 3 && saved.voted_for == "a");
}

void TwoImages(const fs::path& path) {
  ReplicaConfig config{"fees", "a", {{"a", "b", "c"}, {}}};
  auto session = Store::Open(path, true, config, "book/1");
  assert(!session->Pin());
  auto log = session->OpenLog({});
  assert(log->FirstIndex() == 1 && log->LastIndex() == 0);
  assert(!log->SaveTermVote({3, "a"}));
  const std::array entries{LogEntryView{2, EntryKind::kNoOp}, LogEntryView{2, EntryKind::kData, "41:7"},
                           LogEntryView{3, EntryKind::kData, "42:2"}};
  assert(!log->ReplaceSuffix(0, entries));

  const SnapshotMetadata first{{2, 2}, config.initial_voters};
  const auto before = WriteImage("fees", "book/1", first, "7/41:7");
  assert(!session->Publish(before));
  auto reader = session->Pin();
  assert(reader && !log->CompactPrefix(3));
  log.reset();

  if (!path.empty()) {
    // The session owns the lease between driver instances. A second
    // spelling of the same directory cannot start a second writer.
    try {
      Store::Open(path / ".", false, config, "book/1");
      assert(false);
    } catch (const std::system_error& error) {
      assert(error.code() == std::errc::resource_unavailable_try_again);
    }
  }

  log = session->OpenLog(first.position);
  CheckVote(*log);
  LogEntry suffix;
  assert(log->FirstIndex() == 3 && log->LastIndex() == 3 && !log->Term(2));
  assert(!log->Read(3, suffix) && suffix.term == 3 && suffix.data == "42:2");

  const SnapshotMetadata second{{3, 3}, config.initial_voters};
  const auto after = WriteImage("fees", "book/1", second, "9/41:7/42:9");
  assert(!session->Publish(after));
  assert(!log->CompactPrefix(4));
  auto latest = session->Pin();
  assert(latest && *latest->record == after);
  log.reset();
  session.reset();

  // Neither reader borrows the session, the disk or the other reader.
  assert(reader->view.snapshot.position.term == 2 && reader->view.snapshot.position.index == 2);
  assert(reader->view.state == "7/41:7" && *reader->record == before);
  reader.reset();
  assert(latest->view.state == "9/41:7/42:9" && latest->view.snapshot.position.index == 3);
}

void Reopen(const fs::path& path) {
  ReplicaConfig config{"fees", "a", {}};
  auto session = Store::Open(path, false, config, "book/1");
  const auto pin = session->Pin();
  assert(pin && pin->view.group == "fees" && pin->view.format == "book/1");
  assert(pin->view.state == "9/41:7/42:9" && pin->view.snapshot.voters.peers == config.initial_voters.peers);
  auto log = session->OpenLog(pin->view.snapshot.position);
  CheckVote(*log);
  assert(log->FirstIndex() == 4 && log->LastIndex() == 3);
}

}  // namespace
}  // namespace quorumkit::raft::peer

int main(int argc, char** argv) {
  using namespace quorumkit::raft::peer;
  if (argc == 2) {
    // Leave the closed disk for the read-only command-line client.
    TwoImages(argv[1]);
    return 0;
  }
  assert(argc == 1);
  TwoImages({});
  auto path = (std::filesystem::temp_directory_path() / "quorumkit-session.XXXXXX").string();
  assert(mkdtemp(path.data()));
  TwoImages(path);
  Reopen(path);
  std::filesystem::remove_all(path);
}
