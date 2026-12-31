// A worker reserves the copy before A saves 7. Which bytes can it
// publish if A saves 9 and closes before the worker gets its next turn?
#include <unistd.h>

#include <cassert>
#include <cstdlib>
#include <fstream>
#include <future>

#include "quorumkit/raft/backup.hpp"
#include "quorumkit/raft/seed.hpp"

namespace {

namespace fs = std::filesystem;
using quorumkit::raft::Backup;
using quorumkit::raft::Peer;

#ifdef QUORUMKIT_RAFT_BACKUP
std::string Read(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  assert(input);
  return {std::istreambuf_iterator<char>(input), {}};
}

void Run(const fs::path& root, const Backup::Options& request) {
  const auto disk = root / "voter";
  int total = 0;
  const Peer::Options options{"fees",
                              "a",
                              disk,
                              [&](auto entry) { total += std::stoi(entry.data); },
                              [&](auto image) { return [&, saved = std::stoi(image.data)] { total = saved; }; },
                              "test-sum/1"};
  std::string selected;
  auto job = std::async(std::launch::async, [&] { return Backup(request); }).get();
  {
    auto a = Peer::Create(options, {"a"}, 0);
    const auto now = a.GetStatus().deadline_ms;
    a.Tick(now);
    const auto term = a.GetStatus().term;
    assert(a.Propose(term, "7", now).index == 2 && total == 7);
    a.Snapshot(std::to_string(total), now);
    selected = Read(disk / "quorumkit/image");

    // The job can move between threads. The voter belongs to its owner.
    std::thread other([&] {
      try {
        (void)job.Pin(a);
        assert(false);
      } catch (const std::logic_error&) {
      }
    });
    other.join();
    const auto cut = job.Pin(a);
    assert(cut && cut->index == 2 && cut->term == term);
    assert(a.Propose(term, "2", now).index == 3 && total == 9);
    a.Snapshot(std::to_string(total), now);
    assert(selected != Read(disk / "quorumkit/image"));
  }
  fs::remove_all(disk);
  std::async(std::launch::async, [copy = std::move(job)]() mutable { copy.Finish(); }).get();
  const auto ready = request.spool / request.job;
  assert(Read(ready / "image") == selected && !Read(ready / "ready").empty());

  try {
    Backup duplicate(request);
    assert(false);
  } catch (const std::system_error& failure) {
    assert(failure.code() == std::errc::file_exists);
  }
}

void Drain(const fs::path& root) {
  const auto spool = (root / "copies").string();
  const auto path = (root / "second").string();
  quorumkit_raft_export_options request{spool.c_str(), "registry", "second",          "fees",
                                        "test-sum/1",  2,          256 * 1024 * 1024, 1024 * 1024};
  const char* voters[] = {"a"};
  const quorumkit_raft_peer_options options{"fees",      "a",         path.c_str(), QUORUMKIT_RAFT_BOOTSTRAP,
                                            {voters, 1}, "test-sum/1"};
  quorumkit_raft_peer* peer = nullptr;
  assert(quorumkit_raft_peer_open(&options, 0, &peer) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_peer_view view;
  assert(quorumkit_raft_peer_inspect(peer, &view) == QUORUMKIT_RAFT_PEER_OK);
  const auto now = view.deadline_ms;
  assert(quorumkit_raft_peer_tick(peer, now) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_inspect(peer, &view) == QUORUMKIT_RAFT_PEER_OK);

  quorumkit_raft_export* copy = nullptr;
  assert(quorumkit_raft_export_reserve(&request, &copy) == QUORUMKIT_RAFT_EXPORT_OK);
  quorumkit_raft_log_position cut{};
  assert(quorumkit_raft_peer_pin(peer, copy, &cut) == QUORUMKIT_RAFT_EXPORT_NOT_READY && !cut.index);
  quorumkit_raft_export_close(copy);

  const uint8_t fee = '7';
  quorumkit_raft_log_position actual;
  assert(quorumkit_raft_peer_submit(peer, now, view.term, {&fee, 1}, &actual) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_export_reserve(&request, &copy) == QUORUMKIT_RAFT_EXPORT_OK);
  assert(quorumkit_raft_peer_pin(peer, copy, &cut) == QUORUMKIT_RAFT_EXPORT_BUSY && !cut.index);
  quorumkit_raft_effect event;
  assert(quorumkit_raft_peer_next(peer, &event) == QUORUMKIT_RAFT_PEER_OK && event.kind == QUORUMKIT_RAFT_APPLY);
  assert(quorumkit_raft_peer_pin(peer, copy, &cut) == QUORUMKIT_RAFT_EXPORT_BUSY);
  assert(quorumkit_raft_peer_next(peer, &event) == QUORUMKIT_RAFT_PEER_EMPTY);
  assert(quorumkit_raft_peer_snapshot(peer, now, {&fee, 1}) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_pin(peer, copy, &cut) == QUORUMKIT_RAFT_EXPORT_OK && cut.index == actual.index);
  assert(quorumkit_raft_peer_pin(peer, copy, &cut) == QUORUMKIT_RAFT_EXPORT_INVALID);
  quorumkit_raft_peer_close(peer);
  assert(quorumkit_raft_export_finish(copy) == QUORUMKIT_RAFT_EXPORT_OK);
  assert(quorumkit_raft_export_finish(copy) == QUORUMKIT_RAFT_EXPORT_INVALID);
  quorumkit_raft_export_close(copy);
}
#endif

}  // namespace

int main() {
  auto pattern = (fs::temp_directory_path() / "quorumkit-export.XXXXXX").string();
  assert(mkdtemp(pattern.data()));
  const fs::path root(pattern);
  const auto spool = root / "copies";
  fs::create_directory(spool);
  fs::permissions(spool, fs::perms::owner_all);
  const Backup::Options request{spool, "registry", "first", "fees", "test-sum/1", 2, 256 * 1024 * 1024, 1024 * 1024};
#ifdef QUORUMKIT_RAFT_BACKUP
  Run(root, request);
  Drain(root);
#else
  try {
    Backup absent(request);
    assert(false);
  } catch (const std::system_error& error) {
    assert(error.code() == std::errc::operation_not_supported && fs::is_empty(spool));
  }
#endif
  // Installed SDKs expose the same ABI in both builds. No approval
  // exists in this fresh directory. Neither call may create a voter.
  const auto empty = root / "restore";
  fs::create_directory(empty);
  fs::permissions(empty, fs::perms::owner_all);
  const quorumkit::raft::SeedOptions seed{empty, "alice", 1, {}, "fees-east", "a", "test-sum/1", 1 << 20, 4096};
  try {
    (void)quorumkit::raft::RestoreSeed(seed, quorumkit::raft::SeedMode::kCreate, [](auto, auto) { return true; });
    assert(false);
#ifdef QUORUMKIT_RAFT_BACKUP
  } catch (const std::runtime_error&) {
#else
  } catch (const std::system_error& error) {
    assert(error.code() == std::errc::operation_not_supported);
#endif
  }
  assert(fs::is_empty(empty));
  fs::remove_all(root);
}
