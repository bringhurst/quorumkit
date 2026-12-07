#include <unistd.h>

#include <array>
#include <cassert>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

#include "../packets.hpp"
#include "../peer_endpoint.hpp"
#include "../snapshot_payload.hpp"
#include "quorumkit/braft/driver.hpp"
#include "quorumkit/braft/hard_state.hpp"
#include "quorumkit/braft/snapshot_files.hpp"

namespace {

namespace compat = quorumkit::braft;

void MatchSnapshotReaderToPeerEndpoint() {
  constexpr auto kSender = "127.0.0.1:5000:7:0";
  assert(compat::detail::PeerEndpoint(kSender) == "127.0.0.1:5000");
  assert(compat::detail::PeerEndpoint("127.0.0.1:5000:7") == "127.0.0.1:5000");
  assert(compat::detail::PeerEndpoint("[::1]:5000:7:0") == "[::1]:5000");
  assert(compat::detail::PeerEndpoint("[::1]:5000").empty());
  assert(compat::detail::PeerEndpoint("127.0.0.1:5000:7:1").empty());
  assert(compat::detail::PeerEndpoint("127.0.0.1:5000:7:").empty());
  assert(compat::detail::PeerEndpoint("127.0.0.1:5000:").empty());

  compat::InstallSnapshotRequest request{.group_id = "g",
                                         .server_id = kSender,
                                         .peer_id = "127.0.0.1:5001:7:0",
                                         .term = 2,
                                         .snapshot = {.index = 3, .term = 2, .peers = {kSender}},
                                         .uri = "remote://127.0.0.1:5000/12"};
  compat::RpcPacket packet;
  assert(!compat::EncodeInstallSnapshot(request, packet));
  compat::detail::DownloadOffer offer;
  assert(!compat::detail::DecodeSnapshot(packet, offer));
  assert(offer.request.route.from == kSender && offer.reader.address == "127.0.0.1:5000");

  for (auto uri : {"remote://127.0.0.1:5000:7/12", "remote://127.0.0.1:5001/12"}) {
    request.uri = uri;
    assert(!compat::EncodeInstallSnapshot(request, packet));
    assert(compat::detail::DecodeSnapshot(packet, offer) == std::errc::invalid_argument);
  }
}

void RejectInvalidStorageDirectories() {
  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-paths.XXXXXX").string();
  assert(mkdtemp(pattern.data()) != nullptr);
  const std::filesystem::path root = pattern;
  const compat::StorageDirectories paths{
      .log = root / "entries", .raft_meta = root / "votes", .snapshot = root / "images"};
  std::filesystem::create_directory(paths.log);
  std::filesystem::create_directory(paths.raft_meta);

  constexpr auto kPeer = "127.0.0.1:5000:0:0";
  std::error_code ec;
  const auto open = [&](compat::StorageDirectories directories) {
    return compat::Driver::Open(
        {.data_directory = root / "unused",
         .group_id = "g",
         .local_peer = kPeer,
         .snapshot_voters = {},
         .storage_directories = std::move(directories)},
        {}, 0, [](auto, const auto&) { return std::error_code{}; }, ec);
  };
  assert(!open(paths) && ec == std::errc::no_such_file_or_directory);
  assert(std::filesystem::is_empty(paths.log));

  std::filesystem::create_directory_symlink(paths.log, paths.snapshot);
  assert(!open(paths) && ec == std::errc::not_a_directory);
  assert(std::filesystem::is_empty(paths.log));

  auto alias = paths;
  alias.snapshot = paths.raft_meta / ".." / paths.log.filename();
  assert(!open(alias) && ec == std::errc::invalid_argument);
  assert(std::filesystem::is_empty(paths.log));

  const auto snapshots = root / "snapshots";
  const auto published = snapshots / "snapshot_00000000000000000003";
  std::filesystem::create_directories(published / "entries");
  auto nested = paths;
  nested.snapshot = snapshots;
  nested.log = published / "entries";
  assert(!open(nested) && ec == std::errc::invalid_argument);
  std::swap(nested.log, nested.snapshot);
  assert(!open(nested) && ec == std::errc::invalid_argument);
  assert(std::filesystem::is_empty(published / "entries"));
  assert(std::filesystem::is_empty(paths.raft_meta));
  std::filesystem::remove_all(root);
}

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

  constexpr auto kPeer = "127.0.0.1:5000:0:0";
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

  // Simulate a snapshot written by braft with a witness in its configuration.
  const auto metadata = snapshot_path / "__raft_snapshot_meta";
  std::fstream file(metadata, std::ios::in | std::ios::out | std::ios::binary);
  const std::string bytes{std::istreambuf_iterator<char>{file}, {}};
  const auto peer = bytes.find(kPeer);
  assert(peer != std::string::npos);
  file.seekp(static_cast<std::streamoff>(peer + std::string_view{kPeer}.size() - 1));
  file.put('1');
  file.close();
  assert(file);
  assert(!open() && ec == std::errc::illegal_byte_sequence && loaded == 0);
  check_original_log();

  assert(!compat::SaveSnapshotManifest(snapshot_path, manifest));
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

void PruneOnlySupersededSnapshots() {
  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-prune.XXXXXX").string();
  assert(mkdtemp(pattern.data()) != nullptr);
  const std::filesystem::path storage = pattern;
  const auto publish = [&](int64_t index) {
    const auto number = std::to_string(index);
    const auto directory = storage / ("snapshot_" + std::string(20 - number.size(), '0') + number);
    std::filesystem::create_directory(directory);
    std::ofstream(directory / "state") << index;
    assert(!compat::SaveSnapshotManifest(
        directory, {.index = index,
                    .term = 1,
                    .peers = {"127.0.0.1:5000:0"},
                    .old_peers = {},
                    .files = {{.name = "state", .user_meta = {}, .source = {}, .checksum = {}}}}));
    return directory;
  };

  const auto oldest = publish(1);
  const auto served = publish(2);
  const auto latest = publish(3);
  assert(compat::PruneSnapshots(storage, 2) == std::errc::invalid_argument);
  assert(std::filesystem::exists(oldest));

  std::filesystem::remove(latest / "state");
  assert(compat::PruneSnapshots(storage, 3) == std::errc::no_such_file_or_directory);
  assert(std::filesystem::exists(oldest));
  std::ofstream(latest / "state") << "3";

  std::error_code ec;
  auto reader = compat::SnapshotFiles::Open(served, {.reader_id = 1}, ec);
  assert(reader && !ec);
  assert(!compat::PruneSnapshots(storage, 3));
  assert(!std::filesystem::exists(oldest));
  assert(std::filesystem::exists(served / "state"));
  assert(std::filesystem::exists(latest / "state"));

  reader.reset();
  assert(!compat::PruneSnapshots(storage, 3));
  assert(!std::filesystem::exists(served));
  assert(std::filesystem::exists(latest / "state"));
  std::filesystem::remove_all(storage);
}

}  // namespace

int main() {
  MatchSnapshotReaderToPeerEndpoint();
  RejectInvalidStorageDirectories();
  VerifyBeforeRebasing();
  RemoveOnlyAbandonedSnapshots();
  PruneOnlySupersededSnapshots();
}
