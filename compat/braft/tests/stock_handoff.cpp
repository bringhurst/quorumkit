#include "stock_fixture.hpp"

namespace stock_test {

void DiskHandoff() {
  TempDirectory root;
  const compat::StorageDirectories paths{
      .log = root.Path() / "entries", .raft_meta = root.Path() / "votes", .snapshot = root.Path() / "images"};
  StockServer server;
  const auto peer = server.Peer();
  uint64_t original_term;
  {
    StockState app;
    StockNode stock(peer, paths, {peer}, app, 120);
    original_term = app.applied.WaitForLeader();
    stock.Submit(original_term, "stock write");
    app.applied.WaitForData({"stock write"});
  }

  uint64_t migrated_term;
  {
    std::error_code error;
    std::vector<std::string> data;
    auto driver = compat::Driver::Open(
        {.data_directory = root.Path() / "unused",
         .group_id = kGroup,
         .local_peer = peer.to_string(),
         .snapshot_voters = {},
         .storage_directories = paths},
        {.election_timeout_ms = 100, .election_jitter_ms = 0, .heartbeat_ms = 10}, 0,
        [&](auto, const auto& entry) {
          if (entry.type == compat::EntryType::kData) {
            data.push_back(entry.payload);
          }

          return std::error_code{};
        },
        error);
    Check(error, "open stock braft log with QuorumKit");
    Check(driver->Tick(100), "elect QuorumKit");
    compat::ReplicaView view;
    Check(driver->GetView(view), "inspect migrated replica");
    migrated_term = view.status.hard_state.term;
    Require(view.leader_ready && migrated_term > original_term, "check migrated term");
    Require(data == std::vector<std::string>{"stock write"}, "replay stock braft proposal");

    Check(driver->SaveSnapshot(100,
                               [&](const auto& directory, auto& files) {
                                 std::ofstream file(directory / "state");
                                 file << data.front();
                                 file.close();
                                 files.push_back({.name = "state", .user_meta = {}, .source = {}, .checksum = {}});
                                 return file ? std::error_code{} : std::make_error_code(std::errc::io_error);
                               }),
          "capture a snapshot in the configured directory");

    quorumkit::raft::LogPosition position;
    Check(driver->Submit(100, migrated_term, "quorumkit write", position), "write QuorumKit proposal");
    Require(driver->AppliedIndex() == position.index, "apply QuorumKit proposal");
  }

  StockState recovered;
  Require(!std::filesystem::exists(root.Path() / "unused"), "leave the default layout untouched");
  StockNode stock(peer, paths, {}, recovered, 120);
  Require(recovered.applied.WaitForLeader() > migrated_term, "check rollback term");
  recovered.applied.WaitForData({"stock write", "quorumkit write"});
}

void BootstrapHandoff(const char* fixture) {
  for (int index : {0, 42}) {
    TempDirectory root;
    StockServer server;
    const auto peer = server.Peer();
    RunChild(fixture, {"bootstrap-fixture", root.Path().string(), peer.to_string(), std::to_string(index)});

    StockState app;
    StockNode node(peer, root.Path(), {}, app, 120);
    const auto term = app.applied.WaitForLeader();
    Require(term > 1, "elect from the bootstrap term");
    node.Submit(term, "after bootstrap");
    if (index != 0) {
      app.applied.WaitForData({"checkpoint\n", "after bootstrap"});
    } else {
      app.applied.WaitForData({"after bootstrap"});
    }
  }
}

#ifdef QUORUMKIT_BRAFT_MERGED_META
bool HasStockMetadata(const char* scheme) {
  // Service registration initializes the stock storage extensions.
  StockServer server;
  if (braft::meta_storage_extension()->Find(scheme)) {
    return true;
  }

  std::cout << "Stock braft does not register " << scheme << '\n';
  return false;
}

int BootstrapSharedMetadataHandoff(const char* fixture, bool mixed) {
  if (!HasStockMetadata(mixed ? "local-mixed" : "local-merged")) {
    return kStockMetadataUnavailable;
  }

  TempDirectory root;
  StockServer server;
  const auto peer = server.Peer();
  const compat::StorageDirectories paths{.log = root.Path() / "log",
                                         .raft_meta = root.Path() / "raft_meta",
                                         .snapshot = root.Path() / "snapshot",
                                         .merged_raft_meta = mixed ? root.Path() / "db" : std::filesystem::path{}};
  for (const auto* path : {&paths.log, &paths.raft_meta, &paths.snapshot, &paths.merged_raft_meta}) {
    if (!path->empty()) {
      std::filesystem::create_directory(*path);
    }
  }

  const auto uri = mixed ? "local-mixed://merged_path=" + paths.merged_raft_meta.string() +
                               "&&single_path=" + paths.raft_meta.string()
                         : "local-merged://" + paths.raft_meta.string();
  RunChild(fixture, {"bootstrap-fixture", root.Path().string(), peer.to_string(), "42", uri});

  StockState app;
  StockNode node(peer, paths, {}, app, 120, uri);
  const auto term = app.applied.WaitForLeader();
  Require(term > 1, "elect with shared metadata and a bootstrap snapshot");
  node.Submit(term, "after bootstrap");
  app.applied.WaitForData({"checkpoint\n", "after bootstrap"});
  return 0;
}

compat::StorageDirectories MetadataPaths(const std::filesystem::path& root, bool mixed) {
  return {.log = root / "entries",
          .raft_meta = root / (mixed ? "flat" : "leveldb"),
          .snapshot = root / "images",
          .merged_raft_meta = mixed ? root / "leveldb" : std::filesystem::path{}};
}

// Stock braft keeps the shared database open until process exit.
void RunStockMetadata(char* binary, const std::filesystem::path& path, const braft::PeerId& peer, uint64_t prior_term,
                      bool mixed) {
  RunChild(binary, {mixed ? "stock-mixed" : "stock-merged", path.string(), butil::endpoint2str(peer.addr).c_str(),
                    std::to_string(prior_term)});
}

void WriteStockMetadata(const std::filesystem::path& root, const char* address, uint64_t prior_term, bool mixed) {
  butil::EndPoint endpoint;
  Require(butil::str2endpoint(address, &endpoint) == 0, "parse stock braft address");
  StockServer server(endpoint);
  const auto peer = server.Peer();

  StockState app;
  const bool rollback = prior_term != 0;
  const auto paths = MetadataPaths(root, mixed);
  auto uri = mixed ? "local-mixed://merged_path=" + paths.merged_raft_meta.string() +
                         "&&single_path=" + paths.raft_meta.string()
                   : "local-merged://" + paths.raft_meta.string();
  StockNode stock(peer, paths, rollback ? std::vector<braft::PeerId>{} : std::vector{peer}, app, 120, std::move(uri));
  const auto term = app.applied.WaitForLeader();
  Require(term > prior_term, "check stock braft term after reopen");
  const std::string data = rollback ? "rollback write" : "stock write";
  stock.Submit(term, data);
  if (rollback) {
    app.applied.WaitForData({"stock write", "quorumkit write", data});
  } else {
    app.applied.WaitForData({data});
  }
}

braft::PeerId StockMetadataPeer() {
  butil::EndPoint address;
  Require(butil::str2endpoint("127.0.0.1:0", &address) == 0, "parse loopback address");
  {
    const butil::fd_guard socket(butil::tcp_listen(address));
    Require(socket >= 0 && butil::get_local_side(socket, &address) == 0, "reserve braft port");
  }

  return braft::PeerId(address, 7);
}

uint64_t WriteWithQuorumKit(const compat::FollowerOptions& options, uint64_t prior_term) {
  std::error_code error;
  std::vector<std::string> applied;
  auto driver = compat::Driver::Open(
      options, {.election_timeout_ms = 100, .election_jitter_ms = 0, .heartbeat_ms = 10}, 0,
      [&](auto, const auto& entry) {
        if (entry.type == compat::EntryType::kData) {
          applied.push_back(entry.payload);
        }

        return std::error_code{};
      },
      error);
  Check(error, "open QuorumKit on stock braft files");
  Require(driver != nullptr, "open QuorumKit on stock braft files");
  Check(driver->Tick(100), "elect QuorumKit using the shared store");
  compat::ReplicaView view;
  Check(driver->GetView(view), "read the new term");
  Require(view.leader_ready && view.status.hard_state.term > prior_term, "advance from the persisted stock term");
  quorumkit::raft::LogPosition position;
  Check(driver->Submit(100, view.status.hard_state.term, "quorumkit write", position), "write using QuorumKit");
  Require(applied == std::vector<std::string>{"stock write", "quorumkit write"}, "apply both writes");
  return view.status.hard_state.term;
}

void MergedMetaHandoff(char* binary) {
  TempDirectory root;
  const auto paths = MetadataPaths(root.Path(), false);
  const auto peer = StockMetadataPeer();
  RunStockMetadata(binary, root.Path(), peer, 0, false);

  compat::FollowerOptions options{.data_directory = {},
                                  .group_id = kGroup,
                                  .local_peer = peer.to_string(),
                                  .snapshot_voters = {},
                                  .storage_directories = paths,
                                  .merged_meta_key = "interop_7"};
  std::error_code error;
  auto flat = options;
  flat.merged_meta_key.reset();
  Require(!compat::FollowerReceiver::Open(flat, error) && error == std::errc::invalid_argument,
          "reject opening a merged metadata directory as a flat file store");

  auto damaged = options;
  const auto damaged_path = root.Path() / "damaged-leveldb";
  std::filesystem::copy(paths.raft_meta, damaged_path, std::filesystem::copy_options::recursive);
  std::filesystem::remove(damaged_path / "CURRENT");
  damaged.storage_directories->raft_meta = damaged_path;
  Require(!compat::FollowerReceiver::Open(damaged, error) && error, "reject an incomplete database");
  Require(!std::filesystem::exists(damaged_path / "CURRENT"), "do not create a replacement database");

  auto wrong_key = options;
  wrong_key.merged_meta_key = "missing_7";
  Require(!compat::FollowerReceiver::Open(wrong_key, error) && error == std::errc::illegal_byte_sequence,
          "reject a nonempty log without its metadata row");

  auto other = options;
  other.group_id = "other";
  other.snapshot_voters.peers = {other.local_peer};
  other.storage_directories->log = root.Path() / "other-log";
  other.storage_directories->snapshot.clear();
  std::filesystem::create_directory(other.storage_directories->log);
  auto duplicate = other;
  duplicate.storage_directories->log = root.Path() / "duplicate-log";
  std::filesystem::create_directory(duplicate.storage_directories->log);
  other.merged_meta_key = "other_7";

  uint64_t term;
  {
    auto follower = compat::FollowerReceiver::Open(options, error);
    Check(error, "recover stock braft vote");
    Require(follower != nullptr, "open stock braft follower");
    quorumkit::raft::Status status;
    Check(follower->GetStatus(status), "read stock braft vote");
    Require(status.hard_state.term > 1 && status.hard_state.has_vote, "recover term and vote from the merged store");
    term = status.hard_state.term;

    Require(!compat::FollowerReceiver::Open(duplicate, error) && error == std::errc::device_or_resource_busy,
            "reject a second owner for the same row");
  }

  auto isolated = compat::FollowerReceiver::Open(other, error);
  Check(error, "open another row in the merged store");
  Require(isolated != nullptr, "open another replica");
  quorumkit::raft::Status status;
  Check(isolated->BeginCampaign(status), "persist another replica's vote");
  Require(status.hard_state.term == 1 && status.hard_state.has_vote, "keep the rows separate");

  const auto migrated_term = WriteWithQuorumKit(options, term);
  isolated.reset();
  RunStockMetadata(binary, root.Path(), peer, migrated_term, false);
}

void MixedMetaHandoff(char* binary) {
  TempDirectory root;
  const auto paths = MetadataPaths(root.Path(), true);
  const auto peer = StockMetadataPeer();
  RunStockMetadata(binary, root.Path(), peer, 0, true);

  compat::HardState stock;
  Check(compat::LoadHardState(paths.raft_meta, stock), "read stock braft flat metadata");
  Require(stock.term > 1 && stock.voted_for == peer.to_string(), "check the stock vote in mixed storage");

  const auto migrated_term = WriteWithQuorumKit({.data_directory = {},
                                                 .group_id = kGroup,
                                                 .local_peer = peer.to_string(),
                                                 .snapshot_voters = {},
                                                 .storage_directories = paths,
                                                 .merged_meta_key = "interop_7"},
                                                static_cast<uint64_t>(stock.term));
  compat::HardState migrated;
  Check(compat::LoadHardState(paths.raft_meta, migrated), "read migrated flat metadata");
  Require(migrated.term == static_cast<int64_t>(migrated_term) && migrated.voted_for == peer.to_string(),
          "persist the vote in mixed storage");
  RunStockMetadata(binary, root.Path(), peer, migrated_term, true);
}

void RecoverMixedMeta() {
  TempDirectory root;
  const auto path = root.Path();
  const compat::StorageDirectories paths{
      .log = path / "entries", .raft_meta = path / "flat", .snapshot = {}, .merged_raft_meta = path / "leveldb"};
  for (const auto* directory : {&paths.log, &paths.raft_meta, &paths.merged_raft_meta}) {
    std::filesystem::create_directory(*directory);
  }

  constexpr const char* local = "127.0.0.1:8401:7";
  constexpr const char* first = "127.0.0.1:8402:7";
  constexpr const char* second = "127.0.0.1:8403:7";
  const compat::FollowerOptions mixed{.data_directory = {},
                                      .group_id = kGroup,
                                      .local_peer = local,
                                      .snapshot_voters = {.peers = {local, first, second}, .old_peers = {}},
                                      .storage_directories = paths,
                                      .merged_meta_key = "interop_7"};
  auto merged = mixed;
  merged.storage_directories->raft_meta = paths.merged_raft_meta;
  merged.storage_directories->merged_raft_meta.clear();

  const auto open = [](const compat::FollowerOptions& options) {
    std::error_code error;
    auto replica = compat::FollowerReceiver::Open(options, error);
    Check(error, "open metadata for recovery");
    Require(replica != nullptr, "recover replica");
    return replica;
  };

  const auto request_vote = [&](compat::FollowerReceiver& replica, int64_t term, const char* candidate, bool& granted) {
    braft::RequestVoteRequest request;
    request.set_group_id(kGroup);
    request.set_peer_id(local);
    request.set_server_id(candidate);
    request.set_term(term);
    request.set_last_log_term(0);
    request.set_last_log_index(0);
    std::string response;
    return replica.RequestVote(request.SerializeAsString(), response, &granted);
  };

  const auto vote = [&](compat::FollowerReceiver& replica, int64_t term, const char* candidate) {
    bool granted = false;
    Check(request_vote(replica, term, candidate, granted), "request vote");
    return granted;
  };

  const auto check_flat = [&](int64_t term, const char* candidate) {
    compat::HardState state;
    Check(compat::LoadHardState(paths.raft_meta, state), "read flat metadata");
    Require(state.term == term && state.voted_for == candidate, "check term and vote in flat metadata");
  };

  Check(compat::SaveHardState(paths.raft_meta, {.term = 3, .voted_for = first}), "seed flat metadata");
  {
    auto replica = open(mixed);
    Require(!vote(*replica, 3, second), "keep the vote from the flat file");
  }
  {
    auto replica = open(merged);
    Require(!vote(*replica, 3, second), "repair the merged store");
    Require(vote(*replica, 4, second), "put a newer vote in the merged store");
  }
  {
    auto replica = open(mixed);
    Require(!vote(*replica, 4, first), "keep the vote from the merged store");
    check_flat(4, second);
    Require(vote(*replica, 5, first), "vote with mixed metadata");
    check_flat(5, first);
  }
  {
    auto replica = open(merged);
    Require(!vote(*replica, 5, second), "persist the same vote in the merged store");
  }

  Check(compat::SaveHardState(paths.raft_meta, {.term = 5, .voted_for = {}}), "clear one side of a vote");
  open(mixed);
  check_flat(5, first);

  {
    auto replica = open(mixed);
    const auto file = paths.raft_meta / "raft_meta";
    const auto backup = paths.raft_meta / "backup";
    std::filesystem::rename(file, backup);
    std::filesystem::create_directory(file);
    bool granted = false;
    Require(request_vote(*replica, 6, second, granted) && !granted, "do not grant a vote after a file write fails");
    quorumkit::raft::Status status;
    Require(bool(replica->GetStatus(status)), "stop after the required metadata write fails");
    std::filesystem::remove(file);
    std::filesystem::rename(backup, file);
  }
  {
    auto replica = open(merged);
    quorumkit::raft::Status status;
    Check(replica->GetStatus(status), "read the merged term after the failed write");
    Require(status.hard_state.term == 5, "leave LevelDB unchanged when the flat write fails");
  }

  Check(compat::SaveHardState(paths.raft_meta, {.term = 5, .voted_for = second}), "write a conflicting vote");
  std::error_code error;
  Require(!compat::FollowerReceiver::Open(mixed, error) && error == std::errc::state_not_recoverable,
          "refuse two votes in the same term");
  check_flat(5, second);
  Require(!vote(*open(merged), 5, second), "leave the merged vote unchanged");
}
#endif

void RollingHandoff() {
  TempDirectory root;
  const auto leader_path = root.Path() / "leader";
  const auto follower_path = root.Path() / "follower";
  const auto handoff_path = root.Path() / "handoff";
  const compat::StorageDirectories handoff_storage{.log = root.Path() / "handoff-entries",
                                                   .raft_meta = root.Path() / "handoff-votes",
                                                   .snapshot = root.Path() / "handoff-images"};
  std::filesystem::create_directory(leader_path);
  std::filesystem::create_directory(follower_path);
  std::filesystem::create_directory(handoff_path);

  StockServer leader_server;
  StockServer follower_server;
  auto handoff_server = std::make_unique<StockServer>();
  const auto leader_peer = leader_server.Peer();
  const auto follower_peer = follower_server.Peer();
  const auto handoff_peer = handoff_server->Peer();
  const std::vector voters{leader_peer, follower_peer, handoff_peer};
  StockState leader_state;
  StockState follower_state;
  StockNode leader(leader_peer, leader_path, voters, leader_state, 1000);
  StockNode follower(follower_peer, follower_path, voters, follower_state, 4000);

  std::vector<std::string> expected{"before migration"};
  uint64_t initial_term;
  {
    StockState handoff_state;
    StockNode handoff(handoff_peer, handoff_storage, voters, handoff_state, 4000);
    initial_term = leader_state.applied.WaitForLeader();
    leader.Submit(initial_term, expected.back());
    handoff_state.applied.WaitForData(expected);
  }
  handoff_server.reset();

  expected.push_back("while the replica is offline");
  leader.Submit(initial_term, expected.back());
  leader_state.applied.WaitForData(expected);
  follower_state.applied.WaitForData(expected);

  uint64_t migrated_term;
  uint64_t resumed_term;
  {
    std::error_code error;
    auto runtime = compat::LiveRuntime::Start(
        {.listen = butil::endpoint2str(handoff_peer.addr).c_str(),
         .authorize = [](auto, const auto& address) { return address.remote_ip == "127.0.0.1"; }},
        error);
    Check(error, "rebind the migrating peer's address");

    Applied applied;
    auto replica = compat::LiveReplica::Open(
        runtime,
        {.replica = {.data_directory = handoff_path,
                     .group_id = kGroup,
                     .local_peer = handoff_peer.to_string(),
                     .snapshot_voters = {},
                     .storage_directories = handoff_storage},
         .driver = {.election_timeout_ms = 4000, .election_jitter_ms = 0, .heartbeat_ms = 60}},
        {.apply =
             [&](auto, const auto& entry) {
               if (entry.type == compat::EntryType::kData) {
                 applied.Append(entry.payload);
               }

               return std::error_code{};
             },
         .load = {},
         .capture = {},
         .view = [&](const auto& view) { applied.Observe(view); },
         .failed = {}},
        error);
    Check(error, "reopen the stock voter with QuorumKit");

    auto other_storage = handoff_storage;
    other_storage.raft_meta = root.Path() / "other-votes";
    std::filesystem::create_directory(other_storage.raft_meta);
    const auto duplicate = compat::LiveReplica::Open(runtime,
                                                     {.replica = {.data_directory = root.Path() / "other",
                                                                  .group_id = "other",
                                                                  .local_peer = handoff_peer.to_string(),
                                                                  .snapshot_voters = {},
                                                                  .storage_directories = std::move(other_storage)}},
                                                     {.apply = [](auto, const auto&) { return std::error_code{}; },
                                                      .load = {},
                                                      .capture = {},
                                                      .view = {},
                                                      .failed = {}},
                                                     error);
    Require(!duplicate && error == std::errc::resource_unavailable_try_again, "lock the configured snapshot store");

    applied.WaitForData(expected);

    leader.TransferTo(handoff_peer);
    migrated_term = applied.WaitForLeader(initial_term);
    expected.push_back("from the migrated leader");
    Submit(*replica, migrated_term, expected.back());
    applied.WaitForData(expected);
    leader_state.applied.WaitForData(expected);
    follower_state.applied.WaitForData(expected);

    RunCommand(
        *replica,
        [migrated_term, target = leader_peer.to_string()](auto& driver, auto now) {
          return driver.TransferLeadership(now, migrated_term, target);
        },
        "transfer back to the stock leader");
    resumed_term = leader_state.applied.WaitForLeader(migrated_term);
    replica->RequestStop();
    replica->Join();
  }

  expected.push_back("while rolling back");
  leader.Submit(resumed_term, expected.back());
  leader_state.applied.WaitForData(expected);
  follower_state.applied.WaitForData(expected);

  StockServer rollback_server(handoff_peer.addr);
  StockState recovered;
  StockNode rolled_back(handoff_peer, handoff_storage, {}, recovered, 4000);
  recovered.applied.WaitForData(expected);

  expected.push_back("after rollback");
  leader.Submit(resumed_term, expected.back());
  leader_state.applied.WaitForData(expected);
  follower_state.applied.WaitForData(expected);
  recovered.applied.WaitForData(expected);
}

}  // namespace stock_test
