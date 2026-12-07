#include <unistd.h>

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

#include "quorumkit/braft/driver.hpp"
#include "quorumkit/braft/hard_state.hpp"
#include "quorumkit/braft/segment_log.hpp"

namespace {

namespace compat = quorumkit::braft;

std::filesystem::path TempDirectory() {
  auto path = (std::filesystem::temp_directory_path() / "quorumkit-reopen-sync.XXXXXX").string();
  assert(mkdtemp(path.data()) != nullptr);
  return path;
}

void SyncLogBeforeReopen() {
  const auto directory = TempDirectory();
  std::error_code ec;
  auto log = compat::SegmentLog::Open(directory, {}, ec);
  assert(log && !ec);

  // The entry reached the file, but its directory entry was not synced.
  assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", directory.c_str(), 1) == 0);
  const compat::LogRecord record{1, compat::EntryType::kData, "command"};
  assert(log->ReplaceSuffix(0, {&record, 1}) == std::errc::io_error);
  log.reset();

  assert(!compat::SegmentLog::Open(directory, {}, ec) && ec == std::errc::io_error);
  assert(unsetenv("QUORUMKIT_FAIL_DIRECTORY_SYNC") == 0);
  log = compat::SegmentLog::Open(directory, {}, ec);
  assert(log && !ec && log->LastIndex() == 1);

  log.reset();
  std::filesystem::remove_all(directory);
}

void SyncVoteBeforeReopen() {
  const auto directory = TempDirectory();
  const auto metadata = directory / "raft_meta";
  std::filesystem::create_directory(metadata);
  std::filesystem::create_directory(directory / "log");
  std::filesystem::create_directory(directory / "snapshot");
  assert(!compat::SaveHardState(metadata, {.term = 1, .voted_for = {}}));

  const std::string peer = "127.0.0.1:5000:0";
  const compat::FollowerOptions options{.data_directory = directory,
                                        .group_id = "g",
                                        .local_peer = peer,
                                        .snapshot_voters = {.peers = {peer}, .old_peers = {}}};
  const compat::DriverOptions timing{.election_timeout_ms = 40, .election_jitter_ms = 0, .heartbeat_ms = 10};
  const auto apply = [](uint64_t, const compat::StoredLogRecord&) { return std::error_code{}; };
  std::error_code ec;
  auto driver = compat::Driver::Open(options, timing, 0, apply, ec);
  assert(driver && !ec);

  // The rename can succeed even though the directory sync fails.
  assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", metadata.c_str(), 1) == 0);
  assert(driver->Tick(40) == std::errc::io_error);
  driver.reset();

  assert(!compat::Driver::Open(options, timing, 41, apply, ec) && ec == std::errc::io_error);
  assert(unsetenv("QUORUMKIT_FAIL_DIRECTORY_SYNC") == 0);
  driver = compat::Driver::Open(options, timing, 42, apply, ec);
  assert(driver && !ec);

  compat::HardState vote;
  assert(!compat::LoadHardState(metadata, vote) && vote.term == 2 && vote.voted_for == peer);
  driver.reset();
  std::filesystem::remove_all(directory);
}

}  // namespace

int main() {
  SyncLogBeforeReopen();
  SyncVoteBeforeReopen();
}
