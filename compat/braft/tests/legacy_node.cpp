#include "callback_voter.hpp"
#include "first_voter.hpp"
#include "learner_term.hpp"
#include "legacy_fixture.hpp"
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
#include <brpc/channel.h>

#include "quorumkit/braft/cli_client.hpp"
#include "snapshot_voter.hpp"
#endif

namespace legacy_test {

template <typename Peer>
void ParseConfiguration() {
  const auto first = Peer("127.0.0.1:5001:0");
  const auto second = Peer("127.0.0.1:5002:7");
  braft::Configuration voters;
  assert(voters.parse_from("127.0.0.1:5002:7:0,,127.0.0.1:5001,127.0.0.1:5002:7") == 0);
  assert(voters.equals(std::vector<braft::PeerId>{first, second}));
  std::ostringstream text;
  text << voters;
  assert(text.str() == first.to_string() + "," + second.to_string());

  assert(voters.parse_from("127.0.0.1:5001:0,127.0.0.1:65536:0") == -1);
  assert(voters.equals(std::vector<braft::PeerId>{first}));
  assert(voters.parse_from("127.0.0.1:5001:2147483648") == -1 && voters.empty());
  assert(voters.parse_from("") == 0 && voters.empty());

  if constexpr (requires(Peer peer) { peer.role; }) {
    assert(voters.parse_from("127.0.0.1:5001:4:1") == 0);
    assert(voters.begin()->to_string() == "127.0.0.1:5001:4:1");
  } else {
    assert(voters.parse_from("127.0.0.1:5001:4:1") == -1);
  }
}

void ExpireCatchupForOfflinePeer() {
  DataDirectory directory;
  Server local;
  Server offline;
  App app;
  braft::Node node("catchup", local.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(local.peer());
  assert(node.init(options) == 0);
  app.WaitForLeader();

  Done add;
  node.add_peer(offline.peer(), &add);
  assert(add.Result() == braft::ECATCHUP);
  std::vector<braft::PeerId> voters;
  assert(node.list_peers(&voters).ok() && options.initial_conf.equals(voters));
  assert(Submit(node, "after timeout") == 0);
  node.shutdown(nullptr);
  node.join();
}

void ChangeAndTransfer() {
  DataDirectory first_dir;
  DataDirectory second_dir;
  Server first_server;
  Server second_server;
  App first;
  App second;
  braft::Node leader("nodes", first_server.peer());
  braft::Node learner("nodes", second_server.peer());
  auto options = first_dir.Options(first);
  options.initial_conf.add_peer(first_server.peer());
  assert(leader.init(options) == 0);
  assert(learner.init(second_dir.Options(second)) == 0);

  const auto term = first.WaitForLeader();
  assert(leader.is_leader() && leader.leader_id() == first_server.peer() && !leader.is_leader_lease_valid());
  const auto timing_budget = options.election_timeout_ms + options.max_clock_drift_ms;
  assert(leader.reset_election_timeout_ms(timing_budget + 1).error_code() == EINVAL);
  assert(leader.reset_election_timeout_ms(745).ok());
  leader.reset_election_timeout_ms(600, 0);
  assert(leader.reset_election_timeout_ms(601).error_code() == EINVAL);
  assert(leader.reset_election_timeout_ms(599).ok());

  assert(Submit(leader, "stale", term + 1) == EPERM);
  assert(Submit(leader, "first") == 0);

  braft::UserLog log;
  assert(leader.read_committed_user_log(1, &log).ok() && log.log_data().to_string() == "first");
  assert(leader.read_committed_user_log(log.log_index() + 1, &log).error_code() == braft::ENOMOREUSERLOG);

  Done change;
  leader.change_peers(options.initial_conf, &change);
  assert(change.Result() == 0);

  const auto before_add = butil::monotonic_time_ms();
  Done add;
  leader.add_peer(second_server.peer(), &add);
  assert(add.Result() == 0);
  braft::NodeStatus status;
  leader.get_status(nullptr);
  leader.get_status(&status);
  assert(status.unstable_followers.empty() && status.stable_followers.size() == 1);
  const auto& replication = status.stable_followers.at(second_server.peer());
  assert(replication.valid && !replication.installing_snapshot);
  assert(replication.next_index == status.last_index + 1);
  assert(replication.last_rpc_send_timestamp >= before_add);
  assert(replication.last_rpc_send_timestamp <= butil::monotonic_time_ms());
  learner.get_status(&status);
  assert(status.stable_followers.empty() && status.unstable_followers.empty());

  auto voters = options.initial_conf;
  voters.add_peer(second_server.peer());
  std::vector<braft::PeerId> listed;
  assert(leader.list_peers(&listed).ok() && voters.equals(listed));
  assert(leader.reset_peers(options.initial_conf).error_code() == ENOTSUP);
  assert(leader.list_peers(&listed).ok() && voters.equals(listed));
  second.WaitForDataAndVoters({"first"}, 2);
  assert(second.LeaderAtApply("first") == first_server.peer());

  assert(leader.transfer_leadership_to(second_server.peer()) == 0);
  assert(second.WaitForLeader() > term);
  assert(Submit(learner, "second") == 0);
  first.WaitForDataAndVoters({"first", "second"}, 2);
  assert(first.LeaderAtApply("second") == second_server.peer());
  second.WaitForDataAndVoters({"first", "second"}, 2);

  learner.enter_readonly_mode();
  Done remove;
  learner.remove_peer(first_server.peer(), &remove);
  assert(remove.Result() == 0);
  assert(learner.list_peers(&listed).ok() && listed == std::vector{second_server.peer()});

  Done remove_last;
  learner.remove_peer(second_server.peer(), &remove_last);
  assert(remove_last.Result() == EINVAL);
  assert(learner.readonly());
  learner.leave_readonly_mode();
  assert(Submit(learner, "third") == 0);
  second.WaitForDataAndVoters({"first", "second", "third"}, 1);

  Done first_stop;
  Done second_stop;
  leader.shutdown(&first_stop);
  leader.shutdown(&second_stop);
  learner.shutdown(nullptr);
  leader.join();
  learner.join();
  assert(first_stop.Result() == 0 && second_stop.Result() == 0);
  assert(first.closed == 1 && second.closed == 1);
}

#ifdef QUORUMKIT_BRAFT_GC
void RemoveLocalData() {
  DataDirectory directory;
  Server server;
  App app;
  braft::Node node("remove", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  assert(node.init(options) == 0);
  app.WaitForLeader();
  assert(Submit(node, "last write") == 0);

  const braft::GCOptions gc{.vgid = "remove_7",
                            .log_uri = options.log_uri,
                            .raft_meta_uri = options.raft_meta_uri,
                            .snapshot_uri = options.snapshot_uri};
  assert(braft::gc_raft_data(gc) == -1 && errno == EWOULDBLOCK);
  assert(Submit(node, "still open") == 0);
  node.shutdown(nullptr);
  node.join();

  auto invalid = gc;
  invalid.raft_meta_uri = options.log_uri + "/nested";
  assert(braft::gc_raft_data(invalid) == -1 && errno == EINVAL);
  assert(std::filesystem::exists(directory.Path() / "log"));

  const auto linked = directory.Path() / "linked";
  std::filesystem::create_directory_symlink(directory.Path() / "raft_meta", linked);
  invalid.raft_meta_uri = "local://" + linked.string();
  assert(braft::gc_raft_data(invalid) == -1);
  assert(std::filesystem::is_symlink(linked));

  const auto leveldb_marker = directory.Path() / "raft_meta" / "CURRENT";
  std::ofstream(leveldb_marker).close();
  assert(braft::gc_raft_data(gc) == -1 && errno == EINVAL);
  assert(std::filesystem::is_regular_file(leveldb_marker));
  std::filesystem::remove(leveldb_marker);

  assert(braft::gc_raft_data(gc) == 0);
  assert(!std::filesystem::exists(directory.Path() / "log"));
  assert(!std::filesystem::exists(directory.Path() / "raft_meta"));
  assert(braft::gc_raft_data(gc) == 0);
}
#endif

void StopOnApplyFailure() {
  DataDirectory directory;
  Server server;
  App app;
  braft::Node node("failure", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  assert(node.init(options) == 0);
  (void)app.WaitForLeader();
  assert(Submit(node, "fail") == braft::ESTATEMACHINE);
  app.WaitForFailure();

  braft::NodeStatus status;
  node.get_status(&status);
  assert(status.state == braft::STATE_ERROR);
}

void ReportApplyingIndex() {
  DataDirectory directory;
  Server server;
  std::promise<int64_t> applying;
  std::promise<void> release;
  auto started = applying.get_future();
  auto resume = release.get_future();
  App app;
  app.applying = [&](int64_t index) {
    applying.set_value(index);
    assert(resume.wait_for(kWait) == std::future_status::ready);
  };

  braft::Node node("applying", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  assert(node.init(options) == 0);
  auto result = std::async(std::launch::async, [&] { return Submit(node, "value", app.WaitForLeader()); });
  assert(started.wait_for(kWait) == std::future_status::ready);
  const auto index = started.get();

  braft::NodeStatus status;
  node.get_status(&status);
  assert(index > 0 && status.applying_index == index);
  assert(status.known_applied_index < index);
  assert(status.committed_index >= index && status.disk_index >= index);
  assert(status.pending_queue_size == 0);

  release.set_value();
  assert(result.wait_for(kWait) == std::future_status::ready && result.get() == 0);
  const auto deadline = std::chrono::steady_clock::now() + kWait;
  do {
    node.get_status(&status);
    if (status.known_applied_index >= index) {
      assert(status.applying_index == 0);
      return;
    }

    std::this_thread::sleep_for(1ms);
  } while (std::chrono::steady_clock::now() < deadline);
  assert(false && "The applied index did not advance");
}

void CheckElectionFlags() {
  using quorumkit::braft::ResolveElectionTiming;
  const auto timing = ResolveElectionTiming(800, 4, 60);
  assert(timing && timing->heartbeat_ms == 200 && timing->jitter_ms == 60);
  assert(ResolveElectionTiming(3)->heartbeat_ms == 2);

  GFLAGS_NAMESPACE::FlagSaver flags;
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_election_heartbeat_factor", "1").empty());
  DataDirectory directory;
  Server server;
  App app;
  braft::Node node("timing", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  assert(node.init(options) == EINVAL);
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_election_heartbeat_factor", "4").empty());
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_election_delay_ms", "60").empty());
  assert(node.init(options) == 0);
  (void)app.WaitForLeader();
  assert(node.reset_election_timeout_ms(250).ok());
  assert(Submit(node, "timed write") == 0);
}

void CheckLogFlags() {
  GFLAGS_NAMESPACE::FlagSaver flags;
  DataDirectory directory;
  Server server;
  App app;
  braft::Node node("limits", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());

  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_segment_size", "0").empty());
  assert(node.init(options) == EINVAL);
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_segment_size", "24").empty());
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_entries_size", "0").empty());
  assert(node.init(options) == EINVAL);
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_entries_size", "1").empty());
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_parallel_append_entries_rpc_num", "0").empty());
  assert(node.init(options) == EINVAL);
  assert(std::filesystem::is_empty(directory.Path()));

  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_parallel_append_entries_rpc_num", "2").empty());
  assert(node.init(options) == 0);
  app.WaitForLeader();
  assert(Submit(node, "rotate") == 0);
  assert(std::filesystem::is_regular_file(directory.Path() / "log" / "log_00000000000000000001_00000000000000000001"));
  node.shutdown(nullptr);
  node.join();
}

template <typename Options, typename Peer>
void RejectWitness() {
  if constexpr (requires(Options options, Peer peer) {
                  options.witness;
                  peer.role;
                }) {
    DataDirectory directory;
    Server server;
    App app;
    Options options = directory.Options(app);
    options.initial_conf.add_peer(server.peer());

    braft::Node node("replica", server.peer());
    options.witness = true;
    assert(node.init(options) == ENOTSUP);

    Peer witness = server.peer();
    witness.role = static_cast<decltype(witness.role)>(1);
    braft::Node witness_node("witness", witness);
    options.witness = false;
    assert(witness_node.init(options) == ENOTSUP);
    assert(std::filesystem::is_empty(directory.Path()));
    assert(app.closed == 0);
  }
}

void RejectLeaderLease() {
  GFLAGS_NAMESPACE::FlagSaver flags;
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_enable_leader_lease", "true").empty());

  DataDirectory directory;
  Server server;
  App app;
  braft::Node node("lease", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  assert(node.init(options) == ENOTSUP);
  assert(std::filesystem::is_empty(directory.Path()));
  assert(app.closed == 0);

  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_enable_leader_lease", "false").empty());
  assert(node.init(options) == 0);
  (void)app.WaitForLeader();
  braft::LeaderLeaseStatus lease;
  node.get_leader_lease_status(&lease);
  assert(lease.state == braft::LEASE_DISABLED && !node.is_leader_lease_valid());
}

void RequestElection() {
  DataDirectory directory;
  butil::fd_guard occupied;
  int first_port = 0;
  Server server([&](butil::EndPoint address) {
    first_port = address.port;
    occupied.reset(butil::tcp_listen(address));
    assert(occupied >= 0);
  });
  assert(first_port > 0 && server.peer().addr.port != first_port);

  App app;
  braft::Node node("election", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  options.election_timeout_ms = 30000;
  assert(node.init(options) == 0);
  assert(node.vote(options.election_timeout_ms + options.max_clock_drift_ms + 1).error_code() == EINVAL);

  assert(node.vote(100).ok());
  (void)app.WaitForLeader();
  assert(node.vote(100).error_code() == EPERM);
  assert(Submit(node, "elected") == 0);
}

class PreparingApp final : public App, public quorumkit::braft::NodeStartup {
 public:
  explicit PreparingApp(const std::filesystem::path& root) : root_(root) {}

  std::error_code PrepareApplication() override {
    ++preparations;
    CheckStoreLocked();
    return fail ? std::make_error_code(std::errc::io_error) : std::error_code{};
  }

  void on_shutdown() override {
    CheckStoreLocked();
    App::on_shutdown();
  }

  int preparations = 0;
  bool fail = true;

 private:
  void CheckStoreLocked() const {
    const butil::fd_guard directory(open(root_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    assert(directory >= 0 && flock(directory, LOCK_EX | LOCK_NB) == -1 && errno == EWOULDBLOCK);
  }

  std::filesystem::path root_;
};

void PrepareAndShutdownWithTheStoreLocked() {
  DataDirectory directory;
  Server server;
  PreparingApp app(directory.Path());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  {
    const butil::fd_guard lock(open(directory.Path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    assert(lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) == 0);
    braft::Node node("prepare", server.peer());
    assert(node.init(options) == EWOULDBLOCK && app.preparations == 0);
  }

  {
    braft::Node node("prepare", server.peer());
    assert(node.init(options) == EIO && app.preparations == 1);
  }

  app.fail = false;
  braft::Node node("prepare", server.peer());
  assert(node.init(options) == 0 && app.preparations == 2);
  (void)app.WaitForLeader();
  assert(Submit(node, "prepared") == 0);

  Done stopped;
  node.shutdown(&stopped);
  assert(stopped.Result() == 0);
  node.join();
  assert(app.closed == 1);

  const butil::fd_guard lock(open(directory.Path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  assert(lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) == 0);
}

void OpenSeparateLocalStores() {
  DataDirectory log_store;
  DataDirectory meta_store;
  Server server;
  const auto records = log_store.Path() / "records";
  const auto terms = meta_store.Path() / "term-and-vote";
  std::filesystem::create_directory(records);
  std::filesystem::create_directory(terms);

  const auto make_options = [&](App& app) {
    auto options = log_store.Options(app);
    options.log_uri = "local://" + records.string() + "/";
    options.raft_meta_uri = "local://" + terms.string();
    options.initial_conf.add_peer(server.peer());
    return options;
  };

  {
    App app;
    braft::Node node("separate", server.peer());
    assert(node.init(make_options(app)) == 0);
    (void)app.WaitForLeader();
    node.enter_readonly_mode();
    braft::NodeStatus status;
    node.get_status(&status);
    assert(status.readonly && node.readonly());
    assert(Submit(node, "read-only") == braft::EREADONLY);
    node.leave_readonly_mode();
    assert(!node.readonly());
    assert(Submit(node, "durable") == 0);

    Done saved;
    node.snapshot(&saved);
    assert(saved.Result() == ENOTSUP);

    DataDirectory other;
    App duplicate_app;
    auto duplicate = make_options(duplicate_app);
    duplicate.log_uri = "local://" + other.Path().string();
    braft::Node duplicate_node("other", server.peer());
    assert(duplicate_node.init(duplicate) == EWOULDBLOCK);
    assert(std::filesystem::is_empty(other.Path()));
  }

  App app;
  braft::Node node("separate", server.peer());
  assert(node.init(make_options(app)) == 0);
  (void)app.WaitForLeader();
  braft::UserLog log;
  assert(node.read_committed_user_log(1, &log).ok());
  assert(log.log_data().to_string() == "durable");
}

void BootstrapReplica(int64_t snapshot_index) {
  DataDirectory directory;
  Server server;
  App seed(snapshot_index == 0 ? std::vector<std::string>{} : std::vector<std::string>{"checkpoint"});
  const auto bootstrap = OptionsForBootstrap(directory.Path(), server.peer(), seed, snapshot_index);
  assert(braft::bootstrap(bootstrap) == 0 && seed.closed == 1);
  assert(braft::bootstrap(bootstrap) == -1 && seed.closed == 1);

  App app;
  braft::Node node("bootstrap", server.peer());
  auto options = directory.Options(app);
  options.snapshot_uri = bootstrap.snapshot_uri;
  options.snapshot_interval_s = 0;
  const int opened = node.init(options);
  if (opened != 0) {
    std::cerr << "Bootstrap reopen failed at snapshot " << snapshot_index << ": " << opened << ' '
              << std::generic_category().message(opened) << '\n';
  }
  assert(opened == 0);
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
  assert(app.restores == (snapshot_index == 0 ? 0 : 1));
#endif
  assert(braft::bootstrap(bootstrap) == -1);
  assert(app.WaitForLeader() > 1);
  assert(Submit(node, "new write") == 0);
  if (snapshot_index == 0) {
    app.WaitForDataAndVoters({"new write"}, 1);
  } else {
    app.WaitForDataAndVoters({"checkpoint", "new write"}, 1);
  }
}

#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
// Take over one stock voter. Both other offices keep running stock braft
// while the replacement leads, snapshots and hands leadership back.
void LeadFromStockDisk(const std::filesystem::path& root, const braft::PeerId& south, const braft::PeerId& north) {
  Server server({}, south.addr);
  App app;
  braft::NodeOptions options;
  options.fsm = &app;
  options.log_uri = "local://" + (root / "log").string();
  options.raft_meta_uri = "local://" + (root / "raft_meta").string();
  options.snapshot_uri = "local://" + (root / "snapshot").string();
  options.snapshot_interval_s = 0;

  // Stock brpc can spend several seconds reconnecting to a restarted
  // voter. Let the first heartbeat arrive before starting an election.
  options.election_timeout_ms = 6000;

  braft::Node node("interop", south);
  assert(node.init(options) == 0);
  app.WaitForDataAndVoters({"Dave"}, 3);
  assert(app.LeaderAtApply("Dave") == north);

  // A successful transfer RPC only means that the old leader accepted
  // the request. Wait for the new leader's application callback.
  brpc::Channel channel;
  brpc::ChannelOptions client;
  client.timeout_ms = 2000;
  client.max_retry = 0;
  assert(channel.Init(north.addr, &client) == 0);
  quorumkit::braft::CliClient office(channel, "interop", north.to_string());
  assert(!office.TransferLeadership(south.to_string()));

  const auto term = app.WaitForLeader();
  assert(Submit(node, "Steve", term) == 0);

  Done snapshot;
  node.snapshot(&snapshot);
  assert(snapshot.Result() == 0);
  assert(Submit(node, "checked", term) == 0);
  assert(node.transfer_leadership_to(north) == 0);

  // Wait for a command from the next leader before closing the disk.
  // This also gives the parent a known commit point to inspect.
  app.WaitForDataAndVoters({"Dave", "Steve", "checked", "filed"}, 3);
  assert(app.LeaderAtApply("filed") == north);
  node.shutdown(nullptr);
  node.join();
}
#endif

}  // namespace legacy_test

int main(int argc, char** argv) {
  using namespace legacy_test;

  if (argc == 2 && std::string_view(argv[1]) == "learner-term") {
    DataDirectory root;
    Server north, south;

    // The shim handles the higher term and ends the change on one worker.
    const int result = quorumkit::braft::test::LearnerTerm{}.Run(root.Path(), north.peer(), south.peer());
    assert(result == EPERM);
    return 0;
  }

  if (argc == 5 && std::string_view(argv[1]) == "callback-voter") {
    const braft::PeerId peer(argv[3]);
    Server server({}, peer.addr);
    quorumkit::braft::test::CallbackVoter{}.Run(argv[2], peer, argv[4]);
    return 0;
  }

  if (argc == 5 && std::string_view(argv[1]) == "first-voter") {
    const braft::PeerId peer(argv[3]);
    Server server({}, peer.addr);
    quorumkit::braft::test::FirstVoter{}.Run(argv[2], peer, std::string_view(argv[4]) == "create");
    return 0;
  }

#ifdef QUORUMKIT_BRAFT_MERGED_META
  if (argc == 2 && std::string_view(argv[1]) == "bootstrap-shared-meta") {
    BootstrapSharedMetadata();
    return 0;
  }
#endif

  if ((argc == 5 || argc == 6) && std::string_view(argv[1]) == "bootstrap-fixture") {
    App seed({"checkpoint"});
    auto options = OptionsForBootstrap(argv[2], braft::PeerId(argv[3]), seed, std::stoll(argv[4]));
    if (argc == 6) {
      options.raft_meta_uri = argv[5];
    }

    return braft::bootstrap(options) == 0 ? 0 : 1;
  }

#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
  if (argc == 2 && std::string_view(argv[1]) == "snapshot-filesystem") {
    CatchUpFromSnapshot(SnapshotCatchUp::kFileSystem);
    CatchUpFromSnapshot(SnapshotCatchUp::kSyncFailure);
    return 0;
  }
#endif

#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  if (argc == 2 && std::string_view(argv[1]) == "stop-snapshot-sender") {
    CatchUpFromSnapshot(SnapshotCatchUp::kStopSender);
    return 0;
  }

  if (argc == 6 && std::string_view(argv[1]) == "round-trip-snapshot-fixture") {
    Server server;
    braft::LocalSnapshotStorage storage(argv[2]);
    storage.set_server_addr(server.peer().addr);
    assert(storage.init() == 0);

    auto* reader = storage.copy_from(argv[3]);
    assert(reader);
#ifdef QUORUMKIT_BRAFT_FILE_COPIER
    braft::RemoteFileCopier copier;
    assert(copier.init(argv[3], nullptr, nullptr) == 0);
    butil::IOBuf fetched;
    assert(copier.copy_to_iobuf("nested/state", &fetched, nullptr) == 0);
    std::ifstream input(std::filesystem::path(reader->get_path()) / "nested/state", std::ios::binary);
    const std::string staged{std::istreambuf_iterator<char>(input), {}};
    assert(!staged.empty() && fetched.to_string() == staged);
#endif

    const auto uri = reader->generate_uri_for_copy();
    assert(!uri.empty());
    quorumkit::braft::test::RunChild(argv[4], {"copy-snapshot-fixture", argv[5], uri});
    assert(storage.close(reader) == 0);
    return 0;
  }
#endif

#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
  if (argc == 5 && std::string_view(argv[1]) == "lead-from-disk") {
    LeadFromStockDisk(argv[2], braft::PeerId(argv[3]), braft::PeerId(argv[4]));
    return 0;
  }

  if (argc == 6 && std::string_view(argv[1]) == "snapshot-voter") {
    const braft::PeerId north(argv[3]), south(argv[4]);
    Server server({}, south.addr);
    quorumkit::braft::test::SnapshotVoter{}.Run(argv[2], north, south, argv[5]);
    return 0;
  }

  if (argc == 4 && std::string_view(argv[1]) == "copy-snapshot-fixture") {
    std::unique_ptr<braft::SnapshotStorage> storage(braft::SnapshotStorage::create(argv[2]));
    assert(storage && storage->init() == 0);
    auto* reader = storage->copy_from(argv[3]);
    assert(reader && storage->close(reader) == 0);
    return 0;
  }
#endif

  assert(argc == 1);
  CreateLocalMetadata();
#ifndef QUORUMKIT_BRAFT_LOG_ENTRIES
  assert(!braft::LogStorage::create("local://unused") && errno == EOPNOTSUPP);
  assert(braft::LogStorage::destroy("local://unused").error_code() == EOPNOTSUPP);
#endif
#ifdef QUORUMKIT_BRAFT_MERGED_META
  CreateMergedMetadata();
  CreateMixedMetadata();
#endif
  ParseConfiguration<braft::PeerId>();
  ExpireCatchupForOfflinePeer();
  ChangeAndTransfer();
#ifdef QUORUMKIT_BRAFT_GC
  RemoveLocalData();
#endif
  StopOnApplyFailure();
  ReportApplyingIndex();
  PrepareAndShutdownWithTheStoreLocked();
  OpenSeparateLocalStores();
  CheckElectionFlags();
  CheckLogFlags();
  RejectWitness<braft::NodeOptions, braft::PeerId>();
  RejectLeaderLease();
  RequestElection();
  BootstrapReplica(0);
  BootstrapRegisteredMetadata(0);
  CreateRegisteredMetadata();
  CreateRegisteredSnapshots();
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
  CreateLocalSnapshots();
#else
  assert(!braft::SnapshotStorage::create("local://unused") && errno == EOPNOTSUPP);
  assert(braft::SnapshotStorage::destroy("local://unused").error_code() == EOPNOTSUPP);
#endif
#ifdef QUORUMKIT_BRAFT_GC
  RemoveRegisteredSnapshots();
#endif
  OpenRegisteredMetadata();
#ifdef QUORUMKIT_BRAFT_MERGED_META
  OpenMergedMetadata();
  BootstrapSharedMetadata();
#ifdef QUORUMKIT_BRAFT_GC
  RemoveMergedMetadata(false);
  RemoveMergedMetadata(true);
#endif
#endif
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
  BootstrapReplica(42);
  BootstrapRegisteredMetadata(42);
  FailBootstrapSnapshot();
  BootstrapRegisteredSnapshot();
  CaptureAndReopen(false);
  CaptureAndReopen(true);
  SkipSnapshotsBelowMinimumGap();
  LimitSnapshotThroughput();
#ifdef QUORUMKIT_BRAFT_LOG_ENTRIES
  ReadLegacyConfigurationRecords();
  CreateLocalLog();
  CreateRegisteredLog();
  OpenLegacyLogStorage(false);
  OpenLegacyLogStorage(true);
  UseCallerOwnedLog();
  BootstrapRegisteredLog(0);
  BootstrapRegisteredLog(42);
#endif
  CatchUpFromSnapshot(SnapshotCatchUp::kLocal);
  CatchUpFromSnapshot(SnapshotCatchUp::kRegistered);
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  CatchUpFromSnapshot(SnapshotCatchUp::kStopSender);
#endif
#endif
}
