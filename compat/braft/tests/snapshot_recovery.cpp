#include <unistd.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "../packets.hpp"
#include "../peer_endpoint.hpp"
#include "../snapshot_chunks.hpp"
#include "../snapshot_cursor.hpp"
#include "../snapshot_payload.hpp"
#include "../storage/proto_file.hpp"
#include "memory_storage.hpp"
#include "quorumkit/braft/append_entries.hpp"
#include "quorumkit/braft/driver.hpp"
#include "quorumkit/braft/hard_state.hpp"
#include "quorumkit/braft/snapshot_download.hpp"
#include "quorumkit/braft/snapshot_files.hpp"
#include "snapshot_transfer.pb.h"
#include "storage_meta.pb.h"

namespace {

namespace compat = quorumkit::braft;

void ReadSparsePayload() {
  const compat::SnapshotDownloadOptions options{.chunk_bytes = 4};
  int calls = 0;
  const compat::StagedSnapshot::Fetch fetch = [&](const auto& request, auto& response) {
    quorumkit::compat::wire::GetFileRequest message;
    assert(message.ParseFromString(request.body) && message.reader_id() == 7 && message.filename() == "payload" &&
           message.count() == 4);
    assert(message.offset() == (calls < 2 ? 0 : 4));
    if (calls++ == 0) {
      return std::make_error_code(std::errc::resource_unavailable_try_again);
    }

    quorumkit::compat::wire::GetFileResponse reply;
    reply.set_read_size(4);
    reply.set_eof(message.offset() == 4);
    assert(reply.SerializeToString(&response.body));
    if (message.offset() == 0) {
      assert(!compat::EncodeFilePiece({2, "x"}, response.attachment));
    }

    return std::error_code{};
  };
  const compat::StagedSnapshot::WaitForRetry retry = [&](auto) {
    assert(calls == 1);
    return std::error_code{};
  };
  const compat::detail::SnapshotChunks stream(7, options, fetch, retry);
  unsigned pieces = 0;
  const auto write = [&](auto piece) {
    assert(piece.offset == 2 && piece.data == "x");
    ++pieces;
    return std::error_code{};
  };

  uint64_t size = 0;
  assert(!stream.ReadFile("payload", 8, write, size) && size == 8 && calls == 3 && pieces == 1);
  calls = 0;
  pieces = 0;
  assert(stream.ReadFile("payload", 7, write, size) == std::errc::file_too_large && calls == 3 && pieces == 1);

  // Schedule a retry ourselves. The first failed fetch must leave the
  // first range due. The second range is a hole through the end of file.
  calls = 0;
  pieces = 0;
  const compat::StagedSnapshot::WaitForRetry no_retry;
  const compat::detail::SnapshotChunks scheduled(7, options, fetch, no_retry);
  compat::detail::SnapshotChunks::Position position;
  assert(scheduled.ReadRange("payload", 8, write, position) == std::errc::resource_unavailable_try_again);
  assert(position.offset == 0 && !position.eof && calls == 1 && pieces == 0);
  assert(!scheduled.ReadRange("payload", 8, write, position));
  assert(position.offset == 4 && !position.eof && calls == 2 && pieces == 1);
  assert(!scheduled.ReadRange("payload", 8, write, position));
  assert(position.offset == 8 && position.eof && calls == 3 && pieces == 1);
  assert(scheduled.ReadRange("payload", 8, write, position) == std::errc::invalid_argument);
  assert(calls == 3);
}

void RejectMetadataAsPayload() {
  compat::SnapshotManifest manifest{.index = 4,
                                    .term = 2,
                                    .peers = {"127.0.0.1:5000:0"},
                                    .old_peers = {},
                                    .files = {{.name = {}, .user_meta = {}, .source = {}, .checksum = {}}}};
  std::string encoded;
  for (const auto* name : {"__raft_snapshot_meta", "__raft_snapshot_meta.tmp", "__raft_snapshot_meta.quorumkit.tmp"}) {
    manifest.files.front().name = name;
    assert(compat::EncodeRemoteSnapshotManifest(manifest, encoded) == std::errc::invalid_argument);
  }

  manifest.files.front().name = "nested/__raft_snapshot_meta";
  assert(!compat::EncodeRemoteSnapshotManifest(manifest, encoded));
}

void CheckSnapshotTransferLimits() {
  compat::SnapshotManifest manifest{.index = 4, .term = 2, .peers = {"127.0.0.1:5000:0"}, .old_peers = {}, .files = {}};
  for (std::size_t i = 0; i < compat::kMaxSnapshotFiles; ++i) {
    manifest.files.push_back({.name = std::to_string(i) + "/empty", .user_meta = {}, .source = {}, .checksum = {}});
  }

  std::string payload;
  assert(!compat::EncodeRemoteSnapshotManifest(manifest, payload));
  compat::SnapshotManifest decoded;
  assert(!compat::DecodeRemoteSnapshotManifest(payload, decoded));
  assert(decoded.files.size() == manifest.files.size());

  // Add a file under an existing directory without going through the encoder.
  quorumkit::compat::wire::LocalSnapshotMeta message;
  assert(message.ParseFromString(payload));
  message.add_files()->set_name("0/extra");
  assert(message.SerializeToString(&payload));
  assert(payload.size() < compat::kMaxSnapshotManifestBytes);
  assert(compat::DecodeRemoteSnapshotManifest(payload, decoded) == std::errc::illegal_byte_sequence);
  assert(decoded.files.size() == manifest.files.size() && decoded.files.front().name == "0/empty");

  manifest.files.front().name = "0/extra/empty";
  assert(compat::EncodeRemoteSnapshotManifest(manifest, payload) == std::errc::invalid_argument);

  for (std::size_t i = 0; i < manifest.files.size(); ++i) {
    auto& name = manifest.files[i].name;
    name = "shared/" + std::to_string(i) + "-";
    name.resize(compat::kMaxSnapshotNameBytes / manifest.files.size(), 'x');
  }

  assert(!compat::EncodeRemoteSnapshotManifest(manifest, payload));
  manifest.files.back().name += 'x';
  assert(compat::EncodeRemoteSnapshotManifest(manifest, payload) == std::errc::invalid_argument);

  manifest.files.resize(1);
  auto& path = manifest.files.front().name;
  path = "root";
  for (std::size_t i = 1; i < compat::kMaxSnapshotPathComponents; ++i) {
    path += "/d";
  }

  assert(!compat::EncodeRemoteSnapshotManifest(manifest, payload));
  path += "/extra";
  assert(compat::EncodeRemoteSnapshotManifest(manifest, payload) == std::errc::invalid_argument);

  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-manifest.XXXXXX").string();
  assert(mkdtemp(pattern.data()));
  assert(compat::SaveSnapshotManifest(pattern, manifest) == std::errc::invalid_argument);

  // An older release could have written a larger manifest.
  assert(!compat::detail::WriteProtoFile(pattern, "__raft_snapshot_meta", message.SerializeAsString()).error);
  assert(!compat::LoadSnapshotManifest(pattern, decoded));
  assert(decoded.files.size() == compat::kMaxSnapshotFiles + 1);
  std::filesystem::remove_all(pattern);
}

std::shared_ptr<const compat::SnapshotRateLimit> CountSnapshotBytes(std::size_t& charged) {
  auto limit = std::make_shared<compat::SnapshotRateLimit>();
  limit->reserve = [&charged](std::size_t requested) {
    charged += requested;
    return requested;
  };

  limit->return_unused = [&charged](std::size_t reserved, std::size_t used, auto) { charged -= reserved - used; };
  return limit;
}

void ServeExternalPayload() {
  const compat::SnapshotManifest manifest{
      .index = 4,
      .term = 2,
      .peers = {"127.0.0.1:5000:0"},
      .old_peers = {},
      .files = {{.name = "nested/payload", .user_meta = "file metadata", .source = {}, .checksum = {}}}};

  auto bytes = std::make_shared<const std::string>("snapshot data");
  std::weak_ptr<const std::string> pinned = bytes;
  unsigned opened = 0;
  bool fail_read = true;
  std::size_t charged = 0;

  std::error_code ec;
  auto reader = compat::SnapshotFiles::Open(
      manifest,
      [bytes, &opened, &fail_read](std::string_view name, compat::SnapshotFiles::Payload& file) {
        assert(name == "nested/payload");
        ++opened;

        file.size = bytes->size();
        file.read = [bytes, &fail_read](uint64_t offset, std::span<char> out) {
          if (fail_read) {
            return std::make_error_code(std::errc::io_error);
          }

          assert(offset <= bytes->size() && out.size() <= bytes->size() - offset);
          std::ranges::copy(std::string_view(*bytes).substr(offset, out.size()), out.begin());
          return std::error_code{};
        };
        return std::error_code{};
      },
      {.reader_id = 5, .max_chunk_bytes = 4, .rate_limit = CountSnapshotBytes(charged)}, ec);
  assert(reader && !ec);
  bytes.reset();
  assert(!pinned.expired());

  const compat::SnapshotDownloadOptions options{.chunk_bytes = 8};
  const compat::StagedSnapshot::Fetch fetch = [&](const auto& call, auto& reply) {
    return reader->GetFile(call, reply);
  };
  const compat::StagedSnapshot::WaitForRetry retry;
  const compat::detail::SnapshotChunks stream(5, options, fetch, retry);
  compat::SnapshotManifest decoded;
  assert(!stream.ReadManifest(decoded) && compat::SameSnapshotMetadata(decoded, manifest) && opened == 0);
  assert(decoded.files.size() == 1 && decoded.files.front().name == manifest.files.front().name &&
         decoded.files.front().user_meta == manifest.files.front().user_meta);

  std::string result;
  const auto write = [&](compat::FilePiece piece) {
    assert(piece.offset == result.size());
    result.append(piece.data);
    return std::error_code{};
  };

  uint64_t size = 0;
  assert(stream.ReadFile("nested/payload", 32, write, size) == std::errc::io_error);
  assert(charged == 0 && opened == 1);

  fail_read = false;
  assert(!stream.ReadFile("nested/payload", 32, write, size));
  assert(result == "snapshot data" && size == result.size() && opened == 5);
  assert(charged == size);

  assert(stream.ReadFile("other-file", 32, write, size) == std::errc::operation_not_permitted && opened == 5);

  reader.reset();
  assert(pinned.expired());
}

void ServeStreamingPayload() {
  const compat::SnapshotManifest manifest{.index = 4,
                                          .term = 2,
                                          .peers = {"127.0.0.1:5000:0"},
                                          .old_peers = {},
                                          .files = {{.name = "stream", .user_meta = {}, .source = {}, .checksum = {}}}};

  constexpr std::string_view payload = "image";
  bool stalled = false;
  std::vector<uint64_t> offsets;
  std::size_t charged = 0;

  std::error_code ec;
  auto reader = compat::SnapshotFiles::Open(
      manifest,
      [&](auto name, auto& file) {
        assert(name == "stream");
        file.read_some = [&](uint64_t offset, std::span<char> bytes, std::size_t& read, bool& eof) {
          assert(bytes.size() <= 4);
          offsets.push_back(offset);
          if (stalled) {
            return std::error_code{};
          }
          if (offsets.size() == 1) {
            return std::make_error_code(std::errc::resource_unavailable_try_again);
          }

          assert(offset <= payload.size());
          const auto piece = payload.substr(offset, bytes.size());
          std::ranges::copy(piece, bytes.begin());
          read = piece.size();
          eof = offset + read == payload.size();
          return std::error_code{};
        };
        return std::error_code{};
      },
      {.reader_id = 6, .max_chunk_bytes = 4, .rate_limit = CountSnapshotBytes(charged)}, ec);
  assert(reader && !ec);

  const compat::SnapshotDownloadOptions options{.chunk_bytes = 8};
  const compat::StagedSnapshot::Fetch fetch = [&](const auto& call, auto& reply) {
    return reader->GetFile(call, reply);
  };
  const compat::StagedSnapshot::WaitForRetry retry = [](auto) { return std::error_code{}; };
  const compat::detail::SnapshotChunks stream(6, options, fetch, retry);
  std::string result;
  const auto write = [&](compat::FilePiece piece) {
    assert(piece.offset == result.size());
    result.append(piece.data);
    return std::error_code{};
  };

  uint64_t size = 0;
  assert(!stream.ReadFile("stream", 32, write, size));
  assert(result == payload && size == 5 && (offsets == std::vector<uint64_t>{0, 0, 4}));
  assert(charged == size);

  stalled = true;
  assert(stream.ReadFile("stream", 32, write, size) == std::errc::io_error);
  assert(result == payload && charged == payload.size());
}

void OpenExternalLog() {
  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-external-log.XXXXXX").string();
  assert(mkdtemp(pattern.data()) != nullptr);
  const std::filesystem::path metadata = pattern;
  constexpr auto kPeer = "127.0.0.1:5000:0";
  assert(!compat::SaveHardState(metadata, {.term = 3, .voted_for = {}}));

  quorumkit::raft::test::Disk log;
  unsigned opens = 0;
  std::vector<std::string> applied;
  const compat::DriverOptions timing{.election_timeout_ms = 40, .election_jitter_ms = 0, .heartbeat_ms = 10};
  const compat::FollowerOptions options{
      .data_directory = {},
      .group_id = "g",
      .local_peer = kPeer,
      .snapshot_voters = {.peers = {kPeer}, .old_peers = {}},
      .storage_directories = compat::StorageDirectories{.log = {}, .raft_meta = metadata, .snapshot = {}},
      .open_log = [&](std::error_code&) {
        ++opens;
        return std::make_unique<quorumkit::raft::test::MemoryStorage>(log);
      }};
  const auto apply = [&](uint64_t, const auto& record) {
    if (record.type == compat::EntryType::kData) {
      applied.push_back(record.payload);
    }
    return std::error_code{};
  };
  std::error_code ec;
  auto driver = compat::Driver::Open(options, timing, 0, apply, ec);
  assert(driver && !ec && opens == 1);
  assert(!driver->Tick(40));
  quorumkit::raft::LogPosition position;
  assert(!driver->Submit(41, 4, "external", position) && position.index == 2);
  assert(log.log.size() == 2 && applied == std::vector<std::string>{"external"});
  compat::HardState durable;
  assert(!compat::LoadHardState(metadata, durable) && durable.term == 4 && durable.voted_for == kPeer);
  assert(log.term_vote.term == 0);

  driver.reset();
  applied.clear();
  driver = compat::Driver::Open(options, timing, 42, apply, ec);
  assert(driver && !ec && opens == 2 && applied.empty());
  assert(!driver->Tick(82));
  assert(applied == std::vector<std::string>{"external"});
  assert(!compat::LoadHardState(metadata, durable) && durable.term == 5);

  driver.reset();
  std::filesystem::remove_all(metadata);
}

class ExternalSnapshots final : public compat::SnapshotBackend {
 public:
  explicit ExternalSnapshots(const quorumkit::raft::test::Disk& log) : log_(log) {}

  std::error_code Find(std::optional<quorumkit::raft::SnapshotMetadata>& latest) override {
    latest = saved;
    return {};
  }

  std::error_code Load(const quorumkit::raft::SnapshotMetadata& expected) override {
    assert(saved && saved->position.index == expected.position.index && saved->position.term == expected.position.term);
    assert(saved->voters.peers == expected.voters.peers && log_.first == expected.position.index + 1);
    ++loads;
    return {};
  }

  quorumkit::raft::SnapshotPublication Capture(const quorumkit::raft::SnapshotMetadata& expected) override {
    saved = expected;
    return {.error = {}, .published = true};
  }

  std::error_code Publish(const compat::StagedSnapshot& stage) override {
    assert(log_.first == 1 && stage.Publication() == compat::SnapshotPublication::kUnchanged);
    std::ifstream file(stage.Directory() / "state", std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(file), {}};
    assert(bytes == "downloaded");
    saved = compat::detail::ToMetadata(stage.Manifest());
    return {};
  }

  std::error_code Export(const quorumkit::raft::SnapshotMetadata& expected, compat::SnapshotExport& offer) override {
    assert(saved && saved->position.index == expected.position.index && saved->position.term == expected.position.term);
    assert(saved->voters.peers == expected.voters.peers);
    offer = {.uri = "remote://127.0.0.1:5001/19", .reader = std::make_shared<int>(19)};
    return {};
  }

  std::optional<quorumkit::raft::SnapshotMetadata> saved;
  unsigned loads = 0;

 private:
  const quorumkit::raft::test::Disk& log_;
};

void UseExternalSnapshots() {
  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-external-snapshots.XXXXXX").string();
  assert(mkdtemp(pattern.data()) != nullptr);
  const std::filesystem::path root = pattern;
  const auto scratch = root / "downloads";
  std::filesystem::create_directory(root / "terms");
  constexpr auto kLocal = "127.0.0.1:5001:0";
  constexpr auto kRemote = "127.0.0.1:5000:0";
  quorumkit::raft::test::Disk disk;
  auto backend = std::make_shared<ExternalSnapshots>(disk);
  const compat::DriverOptions timing{
      .election_timeout_ms = 40, .election_jitter_ms = 0, .heartbeat_ms = 10, .snapshot_backend = backend};
  const compat::FollowerOptions options{
      .data_directory = {},
      .group_id = "g",
      .local_peer = kLocal,
      .snapshot_voters = {.peers = {kLocal}, .old_peers = {}},
      .storage_directories = compat::StorageDirectories{.log = {}, .raft_meta = root / "terms", .snapshot = scratch},
      .open_log = [&](auto&) { return std::make_unique<quorumkit::raft::test::MemoryStorage>(disk); }};
  const compat::Driver::StartupCallbacks startup{};
  std::error_code ec;
  const auto open = [&](compat::TimeMs now) {
    return compat::Driver::Open(
        options, timing, now, [](auto, const auto&) { return std::error_code{}; }, ec, &startup);
  };
  std::filesystem::create_directory(scratch);
  auto driver = open(0);
  assert(driver && !ec && !backend->saved);

  const compat::InstallSnapshotRequest request{.group_id = "g",
                                               .server_id = kRemote,
                                               .peer_id = kLocal,
                                               .term = 2,
                                               .snapshot = {.index = 3, .term = 2, .peers = {kLocal}},
                                               .uri = "remote://127.0.0.1:5000/12"};
  compat::RpcPacket packet;
  assert(!compat::EncodeInstallSnapshot(request, packet));
  const auto capture_file = [](const auto& path, auto& files) {
    std::ofstream(path / "state", std::ios::binary) << "downloaded";
    files.push_back({.name = "state"});
    return std::error_code{};
  };
  auto wrong = request.snapshot;
  wrong.index = 2;
  auto stage = compat::StagedSnapshot::CaptureLocal(scratch, wrong, capture_file, ec);
  std::optional<compat::SnapshotDownloadTask> task;
  compat::RpcPacket response;
  assert(stage && !ec && !driver->BeginSnapshotInstall(1, packet, task, response) && task);
  assert(driver->CompleteSnapshotInstall(2, task->id, stage.get(), {}, response) == std::errc::invalid_argument);
  assert(!backend->saved && backend->loads == 0);

  stage = compat::StagedSnapshot::CaptureLocal(scratch, request.snapshot, capture_file, ec);
  assert(stage && !ec && !driver->BeginSnapshotInstall(3, packet, task, response) && task);
  assert(!driver->CompleteSnapshotInstall(4, task->id, stage.get(), {}, response));
  compat::InstallSnapshotResponse reply;
  assert(!compat::DecodeInstallResponse(response, reply) && reply.success && reply.term == 2);
  assert(driver->AppliedIndex() == 3 && backend->loads == 1 &&
         stage->Publication() == compat::SnapshotPublication::kUnchanged);
  stage.reset();
  assert(std::filesystem::is_empty(scratch));

  driver.reset();
  driver = open(5);
  assert(driver && !ec && driver->AppliedIndex() == 3 && backend->loads == 2);
  assert(!driver->Tick(45));
  compat::SnapshotWrite local;
  assert(driver->PrepareSnapshot(46, local) == std::errc::operation_not_supported);
  assert(!driver->SaveSnapshot(46, {}) && backend->saved->position.index == 4);
  assert(disk.first == 5 && std::filesystem::is_empty(scratch));

  assert(!driver->ChangeVoters(47, 3, {kLocal, kRemote}));
  auto pending = driver->TakeRequests();
  assert(pending.size() == 1 && pending.front().token.method == compat::RpcMethod::kAppendEntries);
  assert(!compat::detail::EncodeAppendReply({.term = 3, .success = false, .last_index = 0}, response.body));
  assert(!driver->Complete(48, pending.front().token, response));
  assert(!driver->Tick(57));
  pending = driver->TakeRequests();
  assert(pending.size() == 1 && pending.front().token.method == compat::RpcMethod::kInstallSnapshot);
  assert(pending.front().token.snapshot_reader);
  compat::InstallSnapshotRequest outgoing;
  assert(!compat::DecodeInstallSnapshot(pending.front().packet, outgoing));
  assert(outgoing.uri == "remote://127.0.0.1:5001/19" && outgoing.snapshot.index == 4);

  driver.reset();
  std::filesystem::remove_all(root);
}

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

// Recovery must load Dave at index two, then replay Steve at three.
// A delayed writer that saved the same image cannot publish it twice.
void SaveBehindApplication() {
  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-delayed-snapshot.XXXXXX").string();
  assert(mkdtemp(pattern.data()));
  const std::filesystem::path root = pattern;
  for (const auto* name : {"log", "raft_meta", "snapshot"}) {
    std::filesystem::create_directory(root / name);
  }

  std::string name;
  std::vector<std::string> events;
  const auto apply = [&](uint64_t index, const auto& entry) {
    if (entry.type == compat::EntryType::kData) {
      name = entry.payload;
      events.push_back(std::to_string(index) + " " + name);
    }

    return std::error_code{};
  };

  compat::Driver::StartupCallbacks startup;
  startup.load = [&](const auto& path, const auto& image) {
    assert(image.index == 2 && std::ifstream(path / "name") >> name);
    events.push_back("load " + name);
    return std::error_code{};
  };

  const auto open = [&] {
    constexpr auto peer = "127.0.0.1:5000:7";
    std::error_code ec;
    auto driver = compat::Driver::Open(
        {.data_directory = root, .group_id = "registry", .local_peer = peer, .snapshot_voters = {{peer}, {}}},
        {.election_timeout_ms = 40, .election_jitter_ms = 0, .heartbeat_ms = 10}, 0, apply, ec, &startup);
    assert(driver && !ec && !driver->Tick(40));
    return driver;
  };

  auto driver = open();
  compat::ReplicaView view;
  assert(!driver->GetView(view) && view.leader_ready);
  const auto term = view.status.hard_state.term;
  quorumkit::raft::LogPosition position;
  assert(!driver->Submit(41, term, "Dave", position));

  // A broken writer leaves no publishable image and no private files.
  compat::SnapshotWrite failed;
  assert(failed.Run({}) == std::errc::invalid_argument);
  assert(!driver->PrepareSnapshot(42, failed));
  assert(failed.Run([](const auto& path, auto&) {
    std::ofstream(path / "name") << "partial";
    return std::make_error_code(std::errc::io_error);
  }) == std::errc::io_error);
  assert(driver->PublishSnapshot(43, failed) == std::errc::invalid_argument);
  assert(std::filesystem::is_empty(root / "snapshot"));

  {
    compat::SnapshotWrite first, late;
    assert(!driver->PrepareSnapshot(44, first));
    assert(!driver->PrepareSnapshot(44, late));

    const auto capture = [name](const auto& path, auto& files) {
      std::ofstream(path / "name") << name;
      files.push_back({.name = "name"});
      return std::error_code{};
    };

    std::thread writer([&] {
      assert(!first.Run(capture) && !late.Run(capture));
      assert(first.Run(capture) == std::errc::invalid_argument);
    });
    assert(!driver->Submit(45, term, "Steve", position));
    writer.join();
    assert(name == "Steve");

    std::optional<compat::PublishedSnapshot> latest;
    assert(!compat::LoadLatestSnapshot(root / "snapshot", latest) && !latest);

    assert(!driver->PublishSnapshot(46, first));
    assert(driver->PublishSnapshot(47, first) == std::errc::invalid_argument);
    assert(driver->PublishSnapshot(48, late) == std::errc::invalid_argument);
    assert(!driver->GetView(view) && view.snapshot.index == 2 && view.applied == 3);
  }

  driver.reset();
  name.clear();
  events.clear();
  driver = open();
  assert((events == std::vector<std::string>{"load Dave", "3 Steve"}));
  driver.reset();
  std::filesystem::remove_all(root);
}

void DelayVoteRepliesOnOpen() {
  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-vote-wait.XXXXXX").string();
  assert(mkdtemp(pattern.data()) != nullptr);
  const std::filesystem::path root = pattern;
  for (const auto* name : {"log", "raft_meta", "snapshot"}) {
    std::filesystem::create_directory(root / name);
  }

  constexpr auto local = "127.0.0.1:5000:7";
  constexpr auto remote = "127.0.0.1:5001:7";
  std::error_code ec;
  auto driver = compat::Driver::Open(
      {.data_directory = pattern,
       .group_id = "g",
       .local_peer = local,
       .snapshot_voters = {.peers = {local, remote}, .old_peers = {}}},
      {.voter_holdoff_ms = 50}, 100, [](auto, const auto&) { return std::error_code{}; }, ec);
  assert(driver && !ec);

  compat::RpcPacket request;
  assert(!compat::detail::EncodeVote({.route = {.group = "g", .from = remote, .to = local}, .term = 2, .last_log = {}},
                                     request.body));
  compat::RpcPacket response;
  quorumkit::raft::protocol::VoteResponse vote;
  assert(!driver->Receive(149, compat::RpcMethod::kRequestVote, request, response));
  assert(!compat::detail::DecodeVoteReply(response.body, vote));
  assert(!vote.granted && vote.rejected_by_lease == true && vote.term == 1);

  assert(!driver->Receive(150, compat::RpcMethod::kRequestVote, request, response));
  assert(!compat::detail::DecodeVoteReply(response.body, vote));
  assert(vote.granted && !vote.rejected_by_lease && vote.term == 2);

  driver.reset();
  std::filesystem::remove_all(pattern);
}

void CheckLeaseWithWireReplies() {
  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-wire-lease.XXXXXX").string();
  assert(mkdtemp(pattern.data()) != nullptr);
  const std::filesystem::path root = pattern;
  constexpr auto a = "127.0.0.1:5000:7";
  constexpr auto b = "127.0.0.1:5001:7";
  const compat::DriverOptions timing{.election_timeout_ms = 40,
                                     .election_jitter_ms = 0,
                                     .heartbeat_ms = 10,
                                     .voter_holdoff_ms = 50,
                                     .leader_lease_ms = 25};
  std::error_code ec;
  const auto open = [&](const std::filesystem::path& directory, std::string_view peer) {
    for (const auto* name : {"log", "raft_meta", "snapshot"}) {
      std::filesystem::create_directories(directory / name);
    }

    return compat::Driver::Open(
        {.data_directory = directory,
         .group_id = "g",
         .local_peer = std::string(peer),
         .snapshot_voters = {.peers = {a, b}, .old_peers = {}}},
        timing, 0, [](auto, const auto&) { return std::error_code{}; }, ec);
  };
  auto leader = open(root / "leader", a);
  assert(leader && !ec);
  auto follower = open(root / "follower", b);
  assert(follower && !ec && !leader->Tick(50));

  const auto send = [&](compat::RpcMethod method, compat::TimeMs receive, compat::TimeMs complete) {
    const auto requests = leader->TakeRequests();
    assert(requests.size() == 1 && requests.front().token.method == method && requests.front().token.peer == b);
    const auto& request = requests.front();
    compat::RpcPacket response;
    assert(!follower->Receive(receive, method, request.packet, response));
    // Transport diagnostics can use a separate clock. The lease uses
    // the driver's event clock and the time the request was queued.
    assert(!leader->Complete(complete, request.token, std::move(response), 1000));
  };
  send(compat::RpcMethod::kPreVote, 50, 50);
  send(compat::RpcMethod::kRequestVote, 50, 50);
  assert(leader->CheckReadLease(50, 2) == std::errc::resource_unavailable_try_again);

  send(compat::RpcMethod::kAppendEntries, 55, 65);
  assert(!leader->CheckReadLease(74, 2));
  assert(leader->CheckReadLease(75, 2) == std::errc::resource_unavailable_try_again);

  follower.reset();
  leader.reset();
  std::filesystem::remove_all(root);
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

// Start two entries short of the signed index limit. A can still put
// the last fee on disk. The previous snapshot must remain readable.
void LastSnapshotCut() {
  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-last-cut.XXXXXX").string();
  assert(mkdtemp(pattern.data()));
  const std::filesystem::path root = pattern;
  const auto storage = root / "snapshot";
  std::filesystem::create_directory(storage);
  std::filesystem::create_directory(root / "log");
  std::filesystem::create_directory(root / "raft_meta");
  assert(!compat::SaveHardState(root / "raft_meta", {.term = 1, .voted_for = {}}));

  constexpr auto kLocal = "127.0.0.1:5000:0";
  constexpr int64_t kBase = INT64_MAX - 2;
  unsigned captures = 0;
  const auto capture = [&](const auto& path, auto& files) {
    std::ofstream(path / "state") << ++captures;
    files.push_back({.name = "state"});
    return std::error_code{};
  };
  std::error_code ec;
  auto stage = compat::StagedSnapshot::CaptureLocal(
      storage, {.index = kBase, .term = 1, .peers = {kLocal}, .old_peers = {}, .files = {}}, capture, ec);
  assert(stage && !ec && !stage->Publish());
  stage.reset();

  // A host can name a cut before the driver elects a leader. Only the
  // published prefix has committed. No new cut is available yet.
  auto follower = compat::FollowerReceiver::Open({.data_directory = root,
                                                  .group_id = "g",
                                                  .local_peer = kLocal,
                                                  .snapshot = {1, kBase},
                                                  .snapshot_voters = {.peers = {kLocal}, .old_peers = {}}},
                                                 ec);
  assert(follower && !ec && follower->CommitIndex() == kBase);
  for (auto index : {int64_t{0}, kBase, kBase + 1, kBase + 2}) {
    assert(follower->SaveSnapshot(index, capture) == std::errc::invalid_argument);
  }
  assert(captures == 1);
  follower.reset();

  unsigned loads = 0;
  const auto load = [&](const auto& path, const auto& manifest) {
    unsigned value = 0;
    assert(std::ifstream(path / "state") >> value);
    assert(manifest.index == kBase + loads && value == loads + 1);
    ++loads;
    return std::error_code{};
  };
  const compat::Driver::StartupCallbacks startup{.prepare = {}, .load = load};
  const auto open = [&] {
    return compat::Driver::Open(
        {.data_directory = root, .group_id = "g", .local_peer = kLocal, .snapshot_voters = {}},
        {.election_timeout_ms = 40, .election_jitter_ms = 0, .heartbeat_ms = 10}, 0,
        [](auto, const auto&) { return std::error_code{}; }, ec, &startup);
  };

  auto driver = open();
  assert(driver && !ec && loads == 1);
  assert(driver->SaveSnapshot(0, capture) == std::errc::invalid_argument);
  assert(!driver->Tick(40) && !driver->SaveSnapshot(41, capture));
  quorumkit::raft::LogPosition fee{};
  assert(!driver->Submit(42, 2, "7", fee) && fee.index == INT64_MAX);
  assert(driver->SaveSnapshot(43, capture) == std::errc::invalid_argument);
  assert(captures == 2 && driver->AppliedIndex() == fee.index);
  driver.reset();

  driver = open();
  assert(driver && !ec && loads == 2 && driver->AppliedIndex() == INT64_MAX - 1);
  driver.reset();
  auto log = compat::SegmentLog::Open(root / "log", {}, ec);
  assert(log && !ec && log->FirstIndex() == INT64_MAX && log->LastIndex() == INT64_MAX);
  compat::StoredLogRecord saved;
  assert(!log->Read(INT64_MAX, saved) && saved.term == 2 && saved.payload == "7");
  log.reset();
  std::filesystem::remove_all(root);
}

void RecoverPublishedSnapshot(bool matching) {
  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-published.XXXXXX").string();
  assert(mkdtemp(pattern.data()) != nullptr);
  const std::filesystem::path root = pattern;
  const auto log_path = root / "log";
  const auto hard_path = root / "raft_meta";
  const auto storage = root / "snapshot";
  for (const auto& path : {log_path, hard_path, storage}) {
    std::filesystem::create_directory(path);
  }

  constexpr auto kLocal = "127.0.0.1:5000:0";
  constexpr auto kLeader = "127.0.0.1:5001:0";
  const int64_t boundary_term = matching ? 2 : 3;
  assert(!compat::SaveHardState(hard_path, {.term = 3, .voted_for = kLeader}));
  std::error_code ec;
  {
    auto log = compat::SegmentLog::Open(log_path, {}, ec);
    assert(log && !ec);
    constexpr std::array entries{compat::LogRecord{.term = 1, .type = compat::EntryType::kData, .payload = "one"},
                                 compat::LogRecord{.term = 2, .type = compat::EntryType::kData, .payload = "two"},
                                 compat::LogRecord{.term = 2, .type = compat::EntryType::kData, .payload = "suffix"}};
    assert(!log->ReplaceSuffix(0, entries));
  }

  // Leave the restore point on disk just after publication and before any log edit.
  {
    auto snapshot = compat::StagedSnapshot::CaptureLocal(
        storage, {.index = 2, .term = boundary_term, .peers = {kLocal, kLeader}, .old_peers = {}, .files = {}},
        [](const auto& directory, auto& files) {
          std::ofstream payload(directory / "state");
          payload << "checkpoint";
          payload.close();
          assert(payload);
          files.push_back({.name = "state", .user_meta = {}, .source = {}, .checksum = {}});
          return std::error_code{};
        },
        ec);
    assert(snapshot && !ec && !snapshot->Publish());
  }

  std::vector<std::string> applied;
  const compat::Driver::StartupCallbacks startup{.prepare = {}, .load = [&](const auto& path, const auto& manifest) {
                                                   assert(manifest.index == 2 && manifest.term == boundary_term);
                                                   std::ifstream file(path / "state");
                                                   std::string data;
                                                   assert(file >> data);
                                                   applied.push_back(std::move(data));
                                                   return std::error_code{};
                                                 }};
  auto driver = compat::Driver::Open(
      {.data_directory = root, .group_id = "g", .local_peer = kLocal, .snapshot_voters = {}}, {}, 0,
      [&](auto index, const auto& record) {
        assert(index == 3);
        applied.push_back(record.payload);
        return std::error_code{};
      },
      ec, &startup);
  assert(driver && !ec);
  assert(driver->AppliedIndex() == 2 && applied == std::vector<std::string>{"checkpoint"});
  quorumkit::raft::Status status;
  assert(!driver->GetStatus(status) && status.last_log.index == (matching ? 3u : 2u));

  compat::AppendEntriesRequest append{.group_id = "g",
                                      .server_id = kLeader,
                                      .peer_id = kLocal,
                                      .term = 3,
                                      .prev_log_term = matching ? 2 : 3,
                                      .prev_log_index = matching ? 3 : 2,
                                      .committed_index = 3,
                                      .entries = {}};
  if (!matching) {
    append.entries.push_back(
        {.term = 3, .type = compat::EntryType::kData, .data = "replacement", .peers = {}, .old_peers = {}});
  }

  compat::RpcPacket request, response;
  assert(!compat::EncodeAppendEntries(append, request.body, request.attachment));
  assert(!driver->Receive(1, compat::RpcMethod::kAppendEntries, request, response));
  compat::AppendEntriesResponse reply;
  assert(!compat::DecodeAppendResponse(response.body, reply) && reply.success);
  assert(driver->AppliedIndex() == 3);
  const std::vector<std::string> expected{"checkpoint", matching ? "suffix" : "replacement"};
  assert(applied == expected);

  driver.reset();
  std::filesystem::remove_all(root);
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

void DownloadInSteps(const std::filesystem::path& target, const compat::SnapshotManifest& manifest,
                     const compat::SnapshotFiles& reader) {
  using Cursor = compat::detail::SnapshotCursor;
  using Phase = Cursor::Phase;
  std::filesystem::create_directory(target);

  // Three four-byte files each need open, two ranges and close. Add
  // the manifest, one EAGAIN and the final seal. Cancel at every step.
  constexpr unsigned steps = 15;
  for (unsigned stop = 0; stop <= steps; ++stop) {
    assert(std::filesystem::is_empty(target));
    Cursor cursor(target, &manifest, 1, {.chunk_bytes = 3, .max_snapshot_bytes = 12});
    std::string retry;
    bool delayed = false;
    unsigned calls = 0;
    const auto fetch = [&](const auto& request, auto& reply) {
      ++calls;
      if (!retry.empty()) {
        assert(request.body == retry);
        retry.clear();
      } else if (!delayed && cursor.FileIndex() == 1 && cursor.Offset() == 3) {
        retry = request.body;
        delayed = true;
        return std::make_error_code(std::errc::resource_unavailable_try_again);
      }
      return reader.GetFile(request, reply);
    };

    for (unsigned step = 0; step < stop; ++step) {
      assert(!cursor.Take());
      const auto before = calls;
      const auto phase = cursor.Next();
      const auto ec = cursor.Step(fetch);
      assert(calls == before + (phase == Phase::kRange || phase == Phase::kManifest));
      if (ec) {
        assert(ec == std::errc::resource_unavailable_try_again && !retry.empty());
        assert(cursor.Next() == Phase::kRange && cursor.FileIndex() == 1 && cursor.Offset() == 3);
      }
    }

    if (stop < steps) {
      assert(cursor.Next() != Phase::kReady && !cursor.Take());
      continue;
    }

    assert(calls == 8 && delayed && retry.empty() && cursor.Next() == Phase::kReady);
    auto stage = cursor.Take();
    assert(stage && stage->Publication() == compat::SnapshotPublication::kUnchanged && !cursor.Take());
    assert(cursor.Step(fetch) == std::errc::operation_not_permitted);
    for (const auto& file : manifest.files) {
      std::ifstream in(stage->Directory() / file.name);
      std::string value;
      assert(in >> value && value == (file.name == "nested/state" ? "same" : "next"));
    }
  }
  assert(std::filesystem::is_empty(target));
}

void ReuseUnchangedFiles() {
  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-reuse.XXXXXX").string();
  assert(mkdtemp(pattern.data()) != nullptr);
  const std::filesystem::path root = pattern;
  const auto source = root / "source";
  const auto receiver = root / "receiver";
  std::filesystem::create_directory(source);
  std::filesystem::create_directory(receiver);
  std::error_code ec;
  const auto capture = [&](const auto& storage, int64_t index, std::string value) {
    auto stage = compat::StagedSnapshot::CaptureLocal(
        storage, {.index = index, .term = 1, .peers = {"127.0.0.1:5000:0"}},
        [&](const auto& directory, auto& files) {
          std::filesystem::create_directory(directory / "nested");
          std::ofstream(directory / "nested/state") << "same";
          std::ofstream(directory / "changed") << value;
          std::ofstream(directory / "plain") << value;
          files = {{.name = "nested/state", .user_meta = {}, .source = {}, .checksum = "same"},
                   {.name = "changed", .user_meta = {}, .source = {}, .checksum = value},
                   {.name = "plain", .user_meta = {}, .source = {}, .checksum = {}}};
          return std::error_code{};
        },
        ec);
    assert(stage && !ec && !stage->Publish());
    return stage;
  };

  const auto previous = capture(receiver, 1, "past");
  const auto current = capture(source, 2, "next");
  auto reader = compat::SnapshotFiles::Open(current->Directory(), {.reader_id = 1}, ec);
  assert(reader && !ec);
  DownloadInSteps(root / "scheduled", current->Manifest(), *reader);
  int calls = 0;
  const auto download = [&](compat::SnapshotDownloadOptions options) {
    calls = 0;
    return compat::StagedSnapshot::Download(
        receiver, current->Manifest(), 1, options,
        [&](const auto& request, auto& response) {
          ++calls;
          return reader->GetFile(request, response);
        },
        ec);
  };

  auto stage = download({.reuse_local_files = true});
  assert(stage && !ec && calls == 3);
  const auto unchanged = previous->Directory() / "nested/state";
  assert(std::filesystem::equivalent(unchanged, stage->Directory() / "nested/state"));
  assert(!std::filesystem::equivalent(previous->Directory() / "changed", stage->Directory() / "changed"));
  assert(!std::filesystem::equivalent(previous->Directory() / "plain", stage->Directory() / "plain"));
  stage.reset();

  assert(!download({.max_snapshot_bytes = 11, .reuse_local_files = true}) && ec == std::errc::file_too_large);
  stage = download({});
  assert(stage && !ec && calls == 4);
  assert(!std::filesystem::equivalent(unchanged, stage->Directory() / "nested/state"));
  stage.reset();

  std::filesystem::remove(unchanged);
  std::filesystem::create_symlink(current->Directory() / "nested/state", unchanged);
  stage = download({.reuse_local_files = true});
  assert(stage && !ec && calls == 4);
  assert(!std::filesystem::is_symlink(stage->Directory() / "nested/state"));
  stage.reset();

  reader.reset();
  std::filesystem::remove_all(root);
}

// The peer byte API stops at 64 MiB. The file service can still carry
// the correction in the next chunk. Keep two readers on the same image
// while the front desk publishes another one and prunes old files.
void StreamLargeSnapshot() {
  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-stream.XXXXXX").string();
  assert(mkdtemp(pattern.data()) != nullptr);
  const std::filesystem::path root = pattern;
  const auto source = root / "source";
  const auto receiver = root / "receiver";
  std::filesystem::create_directory(source);
  std::filesystem::create_directory(receiver);

  constexpr std::size_t chunk = 1024 * 1024;
  constexpr std::size_t blocks = 64;
  std::error_code ec;
  const auto publish = [&](int64_t index) {
    auto stage = compat::StagedSnapshot::CaptureLocal(
        source, {.index = index, .term = 1, .peers = {"127.0.0.1:5000:0"}},
        [&](const auto& directory, auto& files) {
          std::ofstream state(directory / "registry", std::ios::binary);
          if (index == 1) {
            for (std::size_t i = 0; i < blocks; ++i) {
              state.seekp(i * chunk).put(static_cast<char>(i + 1));
            }

            state.seekp(blocks * chunk) << "Steve";
          } else {
            state << "Shirley";
          }

          state.close();
          assert(state);
          files = {{.name = "registry", .user_meta = {}, .source = {}, .checksum = {}}};
          return std::error_code{};
        },
        ec);
    assert(stage && !ec && !stage->Publish());
    return stage->Directory();
  };

  const auto original = publish(1);
  auto north = compat::SnapshotFiles::Open(original, {.reader_id = 1}, ec);
  assert(north && !ec);
  auto south = compat::SnapshotFiles::Open(original, {.reader_id = 2}, ec);
  assert(south && !ec);
  const auto current = publish(2);
  assert(!compat::PruneSnapshots(source, 2));

  // Lose the connection after one chunk. Discard the partial download
  // and the first reader. The second reader still needs the old file.
  const compat::SnapshotDownloadOptions options{.chunk_bytes = chunk, .max_snapshot_bytes = blocks * chunk + 5};
  unsigned calls = 0;
  auto stage = compat::StagedSnapshot::Download(
      receiver, 1, options,
      [&](const auto& request, auto& reply) {
        if (++calls == 3) {
          return std::make_error_code(std::errc::connection_reset);
        }

        return north->GetFile(request, reply);
      },
      ec);
  assert(!stage && ec == std::errc::connection_reset && std::filesystem::is_empty(receiver));
  north.reset();
  assert(!compat::PruneSnapshots(source, 2) && std::filesystem::exists(original));

  calls = 0;
  stage = compat::StagedSnapshot::Download(
      receiver, 2, options,
      [&](const auto& request, auto& reply) {
        ++calls;
        return south->GetFile(request, reply);
      },
      ec);
  assert(stage && !ec && calls == 1 + blocks + 1 && stage->Manifest().index == 1);
  assert(!stage->Publish());
  south.reset();
  assert(!compat::PruneSnapshots(source, 2));
  assert(!std::filesystem::exists(original) && std::filesystem::exists(current));

  // Verify the whole copy using one block of memory, including the five
  // bytes beyond the byte API limit and the exact end of the file.
  std::ifstream input(stage->Directory() / "registry", std::ios::binary);
  std::string bytes(chunk, '\0');
  for (std::size_t i = 0; i < blocks; ++i) {
    input.read(bytes.data(), bytes.size());
    assert(input && bytes.front() == static_cast<char>(i + 1));
    assert(bytes.find_first_not_of('\0', 1) == std::string::npos);
  }

  input.read(bytes.data(), 5);
  assert(input && bytes.substr(0, 5) == "Steve" && input.peek() == std::char_traits<char>::eof());
  input.close();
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
  compat::SnapshotPrune pass{.active_index = 7};
  assert(compat::PruneSnapshots(storage, 2, &pass) == std::errc::invalid_argument);
  assert(pass.active_index == 7 && std::filesystem::exists(oldest));

  std::filesystem::remove(latest / "state");
  assert(compat::PruneSnapshots(storage, 3) == std::errc::no_such_file_or_directory);
  assert(std::filesystem::exists(oldest));
  std::ofstream(latest / "state") << "3";

  std::error_code ec;
  auto reader = compat::SnapshotFiles::Open(served, {.reader_id = 1}, ec);
  assert(reader && !ec);
  const auto bytes =
      std::filesystem::file_size(served / "state") + std::filesystem::file_size(served / "__raft_snapshot_meta");
  assert(!compat::PruneSnapshots(storage, 3, &pass));
  assert(pass.active_index == 3 && pass.removed_files == 2);
  assert(pass.busy_generations == 1 && pass.remaining_bytes == bytes);
  assert(!std::filesystem::exists(oldest));
  assert(std::filesystem::exists(served / "state"));
  assert(std::filesystem::exists(latest / "state"));

  reader.reset();
  assert(!compat::PruneSnapshots(storage, 3, &pass));
  assert(pass.removed_files == 2 && !pass.busy_generations && !pass.remaining_bytes);
  assert(!std::filesystem::exists(served));
  assert(std::filesystem::exists(latest / "state"));
  std::filesystem::remove_all(storage);
}

}  // namespace

int main() {
  ReadSparsePayload();
  RejectMetadataAsPayload();
  CheckSnapshotTransferLimits();
  ServeExternalPayload();
  ServeStreamingPayload();
  OpenExternalLog();
  UseExternalSnapshots();
  SaveBehindApplication();
  MatchSnapshotReaderToPeerEndpoint();
  DelayVoteRepliesOnOpen();
  CheckLeaseWithWireReplies();
  RejectInvalidStorageDirectories();
  VerifyBeforeRebasing();
  LastSnapshotCut();
  RecoverPublishedSnapshot(true);
  RecoverPublishedSnapshot(false);
  RemoveOnlyAbandonedSnapshots();
  ReuseUnchangedFiles();
  StreamLargeSnapshot();
  PruneOnlySupersededSnapshots();
}
