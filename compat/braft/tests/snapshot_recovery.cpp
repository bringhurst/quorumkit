#include <unistd.h>

#include <array>
#include <cassert>
#include <cstdlib>
#include <fstream>
#include <system_error>

#include "../snapshot_payload.hpp"
#include "quorumkit/braft/driver.hpp"
#include "quorumkit/braft/hard_state.hpp"

namespace {

namespace compat = quorumkit::braft;

void VerifyBeforeRebasing() {
  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-recovery.XXXXXX").string();
  assert(mkdtemp(pattern.data()) != nullptr);
  const std::filesystem::path data = pattern;
  const auto log_path = data / "log";
  const auto hard_path = data / "raft_meta";
  const auto snapshot_path = data / "snapshot" / "snapshot_00000000000000000003";
  std::filesystem::create_directory(log_path);
  std::filesystem::create_directory(hard_path);
  std::filesystem::create_directories(snapshot_path / "app");

  constexpr auto kPeer = "127.0.0.1:5000:0";
  assert(!compat::SaveHardState(hard_path, {.term = 2, .voted_for = {}}));
  std::error_code ec;
  {
    auto log = compat::SegmentLog::Open(log_path, {}, ec);
    assert(log && !ec);
    constexpr std::array entries{compat::LogRecord{.term = 1, .type = compat::EntryType::kData, .payload = "one"},
                                 compat::LogRecord{.term = 1, .type = compat::EntryType::kData, .payload = "two"}};
    assert(!log->ReplaceSuffix(0, entries));
  }

  const compat::SnapshotManifest manifest{
      .index = 3,
      .term = 2,
      .peers = {kPeer},
      .old_peers = {},
      .files = {{.name = "app/state", .user_meta = {}, .source = {}, .checksum = {}}}};
  assert(!compat::SaveSnapshotManifest(snapshot_path, manifest));

  int loaded = 0;
  const compat::Driver::StartupCallbacks startup{.prepare = {}, .load = [&](const auto& path, const auto& restored) {
                                                   assert(path == snapshot_path && restored.index == 3);
                                                   ++loaded;
                                                   return std::error_code{};
                                                 }};
  const auto open = [&] {
    return compat::Driver::Open(
        {.data_directory = data, .group_id = "g", .local_peer = kPeer, .snapshot_voters = {}}, {}, 0,
        [](auto, const auto&) { return std::error_code{}; }, ec, &startup);
  };
  const auto check_original_log = [&] {
    auto log = compat::SegmentLog::Open(log_path, {}, ec);
    assert(log && !ec && log->FirstIndex() == 1 && log->LastIndex() == 2);
  };

  assert(!open() && ec == std::errc::no_such_file_or_directory && loaded == 0);
  check_original_log();
  const auto payload = snapshot_path / "app" / "state";
  const auto outside = data / "outside";
  std::ofstream(outside) << "not in the snapshot";
  std::filesystem::create_symlink(outside, payload);
  assert(!open() && ec == std::errc::too_many_symbolic_link_levels && loaded == 0);
  check_original_log();

  std::filesystem::remove(payload);
  std::ofstream(payload) << "snapshot state";
  auto driver = open();
  assert(driver && !ec && loaded == 1 && driver->AppliedIndex() == 3);
  driver.reset();
  auto log = compat::SegmentLog::Open(log_path, {}, ec);
  assert(log && !ec && log->FirstIndex() == 4 && log->LastIndex() == 3);
  log.reset();
  std::filesystem::remove_all(data);
}

void RemoveOnlyAbandonedSnapshots() {
  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-stage-cleanup.XXXXXX").string();
  assert(mkdtemp(pattern.data()) != nullptr);
  const std::filesystem::path root = pattern;
  const auto storage = root / "snapshot";
  const auto published = storage / "snapshot_00000000000000000003";
  const auto outside = root / "outside";
  std::filesystem::create_directories(published);
  std::filesystem::create_directory(outside);
  std::filesystem::create_directory(storage / "temp");
  std::filesystem::create_directory(storage / "stage.notes");
  std::filesystem::create_directory_symlink(outside, storage / "stage.Linked");

  auto orphan = (storage / "stage.XXXXXX").string();
  assert(mkdtemp(orphan.data()) != nullptr);
  std::ofstream(std::filesystem::path(orphan) / "incomplete") << "staged bytes";
  std::filesystem::create_directory_symlink(outside, std::filesystem::path(orphan) / "external");

  assert(!compat::detail::RemoveAbandonedSnapshots(storage));
  assert(!std::filesystem::exists(orphan));
  assert(std::filesystem::exists(published));
  assert(std::filesystem::exists(storage / "temp"));
  assert(std::filesystem::exists(storage / "stage.notes"));
  assert(std::filesystem::is_symlink(storage / "stage.Linked"));
  assert(std::filesystem::exists(outside));
  assert(!compat::detail::RemoveAbandonedSnapshots(storage));
  std::filesystem::remove_all(root);
}

}  // namespace

int main() {
  VerifyBeforeRebasing();
  RemoveOnlyAbandonedSnapshots();
}
