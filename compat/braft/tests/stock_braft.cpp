#include "callback_voter.hpp"
#include "first_voter.hpp"
#include "learner_term.hpp"
#include "snapshot_voter.hpp"
#include "stock_fixture.hpp"

namespace stock_test {

void VoteDisruptionWireFields() {
  namespace codec = compat::detail;
  namespace protocol = quorumkit::raft::protocol;
  constexpr auto candidate = "127.0.0.1:8001:0";
  constexpr auto peer = "127.0.0.1:8002:0";
  constexpr auto leader = "127.0.0.1:8003:0";

  const protocol::VoteRequest request{.route = {.group = kGroup, .from = candidate, .to = peer},
                                      .term = 4,
                                      .last_log = {.term = 3, .index = 7},
                                      .disrupted_leader = protocol::LeaderDisruption{.peer = leader, .term = 3}};
  std::string body;
  Check(codec::EncodeVote(request, body), "encode disruption vote");
  braft::RequestVoteRequest stock;
  Require(stock.ParseFromString(body) && stock.has_disrupted_leader(), "read disruption on stock braft");
  const auto& disruption = stock.disrupted_leader();
  Require(disruption.peer_id() == leader && disruption.term() == 3, "check disrupted leader and term");

  protocol::VoteRequest decoded;
  Check(codec::DecodeVote(stock.SerializeAsString(), decoded), "decode stock disruption vote");
  Require(decoded.disrupted_leader && decoded.disrupted_leader->peer == leader && decoded.disrupted_leader->term == 3,
          "check disruption in the typed request");
  stock.clear_disrupted_leader();
  Check(codec::DecodeVote(stock.SerializeAsString(), decoded), "decode vote without disruption");
  Require(!decoded.disrupted_leader, "check optional vote field");

  braft::RequestVoteResponse reply;
  reply.set_term(4);
  reply.set_granted(false);
  reply.set_previous_term(3);
  reply.set_disrupted(false);
  reply.set_rejected_by_lease(true);
  protocol::VoteResponse response;
  Check(codec::DecodeVoteReply(reply.SerializeAsString(), response), "decode stock lease refusal");
  Require(response.previous_term == 3 && response.disrupted == false && response.rejected_by_lease == true,
          "check lease reply fields");
  Check(codec::EncodeVoteReply(response, body), "encode lease refusal");
  Require(reply.ParseFromString(body) && reply.has_previous_term() && reply.previous_term() == 3 &&
              reply.has_disrupted() && !reply.disrupted() && reply.rejected_by_lease(),
          "read lease refusal on stock braft");

  reply.clear_previous_term();
  reply.clear_disrupted();
  reply.clear_rejected_by_lease();
  Check(codec::DecodeVoteReply(reply.SerializeAsString(), response), "decode vote reply without lease fields");
  Require(!response.previous_term && !response.disrupted && !response.rejected_by_lease, "check optional reply fields");
}

void ConflictHintWireField() {
  namespace codec = compat::detail;
  namespace protocol = quorumkit::raft::protocol;
  const protocol::AppendResponse mismatch{.term = 4,
                                          .success = false,
                                          .last_index = 32,
                                          .conflict_start = quorumkit::raft::LogPosition{.term = 3, .index = 2}};
  std::string body;
  Check(codec::EncodeAppendReply(mismatch, body), "encode append conflict");
  braft::AppendEntriesResponse stock;
  Require(stock.ParseFromString(body) && stock.term() == 4 && !stock.success() && stock.last_log_index() == 32,
          "stock reply keeps the rejection fields");

  protocol::AppendResponse decoded;
  Check(codec::DecodeAppendReply(body, decoded), "decode append conflict");
  Require(decoded.conflict_start && decoded.conflict_start->term == 3 && decoded.conflict_start->index == 2,
          "decode the conflict term and first index");

  stock.mutable_unknown_fields()->Clear();
  Check(codec::DecodeAppendReply(stock.SerializeAsString(), decoded), "decode stock rejection");
  Require(!decoded.success && !decoded.conflict_start && decoded.last_index == 32, "fall back to the stock last index");

  stock.mutable_unknown_fields()->AddLengthDelimited(1001, "\x08\x03");
  Check(codec::DecodeAppendReply(stock.SerializeAsString(), decoded), "decode incomplete conflict");
  Require(!decoded.conflict_start && !decoded.success, "ignore a hint without an index");
}

void TransferReleaseWireField() {
  namespace codec = compat::detail;
  namespace protocol = quorumkit::raft::protocol;
  constexpr auto leader = "127.0.0.1:8001:0";
  constexpr auto peer = "127.0.0.1:8002:0";

  braft::TimeoutNowRequest stock;
  stock.set_group_id(kGroup);
  stock.set_server_id(leader);
  stock.set_peer_id(peer);
  stock.set_term(4);
  for (const auto field : {std::optional<bool>{}, std::optional{false}, std::optional{true}}) {
    if (field) {
      stock.set_old_leader_stepped_down(*field);
    }

    protocol::TransferRequest request;
    Check(codec::DecodeTransfer({.body = stock.SerializeAsString(), .attachment = {}}, request),
          "decode stock leadership transfer");
    Require(request.old_leader_stepped_down == field, "decode the optional release field");

    compat::RpcPacket encoded;
    Check(codec::EncodeTransfer(request, encoded), "encode leadership transfer");
    braft::TimeoutNowRequest decoded;
    Require(decoded.ParseFromString(encoded.body) && decoded.has_old_leader_stepped_down() == field.has_value() &&
                decoded.old_leader_stepped_down() == field.value_or(false),
            "read the release field on stock braft");

    request.term = std::numeric_limits<uint64_t>::max();
    Require(codec::EncodeTransfer(request, encoded) == std::errc::invalid_argument,
            "reject an unrepresentable transfer term");
  }
}

void MixedPeers() {
  TempDirectory root;
  const auto stock_path = root.Path() / "stock";
  std::filesystem::create_directory(stock_path);
  StockServer server;
  const auto braft_peer = server.Peer();

  std::atomic<bool> allow_peer = true;
  std::atomic<bool> allow_snapshot = false;
  std::atomic<bool> allow_transfer = false;
  std::atomic<bool> allow_membership = false;
  std::error_code error;
  auto runtime = compat::LiveRuntime::Start(
      {.listen = "127.0.0.1:0",
       .authorize = [](auto, const auto& address) { return address.remote_ip == "127.0.0.1"; },
       .authorize_cli =
           [&allow_peer, &allow_snapshot, &allow_transfer, &allow_membership](auto method, const auto& address) {
             const bool membership = method == compat::RpcMethod::kAddPeer ||
                                     method == compat::RpcMethod::kRemovePeer ||
                                     method == compat::RpcMethod::kChangePeers;
             const bool allowed = method == compat::RpcMethod::kGetLeader ||
                                  (method == compat::RpcMethod::kCaptureSnapshot && allow_snapshot.load()) ||
                                  (method == compat::RpcMethod::kTransferLeader && allow_transfer.load()) ||
                                  (membership && allow_membership.load());
             return allowed && address.remote_ip == "127.0.0.1" && address.group == kGroup &&
                    (address.recipient.empty() || allow_peer.load());
           }},
      error);
  Check(error, "listen on QuorumKit port");
  const auto local = braft::PeerId(runtime->Address() + ":7").to_string();

  const std::string first("quorumkit\0write", 15);
  std::atomic<bool> fail_capture = false;
  std::atomic<unsigned> captures = 0;
  const auto capture = [&](const auto& directory, auto& files) {
    ++captures;
    if (fail_capture) {
      return std::make_error_code(std::errc::io_error);
    }

    std::ofstream file(directory / "state", std::ios::binary);
    file.write(first.data(), first.size());
    file.close();
    files.push_back({.name = "state", .user_meta = {}, .source = {}, .checksum = {}});
    return file ? std::error_code{} : std::make_error_code(std::errc::io_error);
  };

  // Hold the first snapshot across the next publication. A successful
  // pass must report the pin. Dropping the reader should finish the job
  // without another capture or a client command.
  std::promise<compat::SnapshotPrune> blocked, removed_files;
  auto skipped = blocked.get_future();
  auto cleaned = removed_files.get_future();
  std::promise<std::error_code> failure;
  auto failed_pass = failure.get_future();
  std::once_flag first_skip, first_removal, first_error;
  const auto observe = [&](const compat::SnapshotPrune& pass) {
    if (pass.busy_generations) {
      std::call_once(first_skip, [&] { blocked.set_value(pass); });
    }
    if (pass.removed_files) {
      std::call_once(first_removal, [&] { removed_files.set_value(pass); });
    }
  };

  StockState stock_state;
  Applied applied;
  auto replica = compat::LiveReplica::Open(
      runtime,
      {.replica = {.data_directory = root.Path() / "quorumkit",
                   .group_id = kGroup,
                   .local_peer = local,
                   .snapshot_voters = {.peers = {local}, .old_peers = {}}},
       .driver = {.election_timeout_ms = 1000, .election_jitter_ms = 0, .heartbeat_ms = 60},
       .prune_snapshots = true},
      {.apply =
           [&](auto, const auto& entry) {
             if (entry.type == compat::EntryType::kData) {
               applied.Append(entry.payload);
             }

             return std::error_code{};
           },
       .load = {},
       .capture = capture,
       .view = [&](const auto& view) { applied.Observe(view); },
       .failed = {},
       .prune_failed = [&](auto ec) { std::call_once(first_error, [&] { failure.set_value(ec); }); },
       .pruned = observe},
      error);
  Check(error, "open mixed QuorumKit replica");
  const auto first_term = applied.WaitForLeader();
  Require(QueryLeader(runtime->Address(), kGroup, local, error) == local && !error, "query the local leader");
  Require(QueryLeader(runtime->Address(), kGroup, {}, error) == local && !error, "query the group leader");
  Require(!QueryLeader(runtime->Address(), kGroup, std::string{}, error) && error == std::errc::invalid_argument,
          "reject an empty peer ID");
  Require(!QueryLeader(runtime->Address(), "other", local, error) && error == std::errc::permission_denied,
          "deny CLI for another group");
  allow_peer = false;
  Require(!QueryLeader(runtime->Address(), kGroup, local, error) && error == std::errc::permission_denied,
          "deny CLI for this peer");
  Require(!QueryLeader(runtime->Address(), kGroup, {}, error) && error == std::errc::permission_denied,
          "deny discovery through a group query when peer access is denied");
  allow_peer = true;

  Submit(*replica, first_term, first);
  applied.WaitForData({first});

  braft::cli::CliOptions cli;
  cli.timeout_ms = 3000;
  cli.max_retry = 0;
  const auto save = [&] { return braft::cli::snapshot(kGroup, braft::PeerId(local), cli); };
  Require(save().error_code() == EACCES, "deny snapshot requests by method");
  Require(captures == 0, "do not capture on denial");
  allow_snapshot = true;
  fail_capture = true;
  Require(save().error_code() == EIO, "report capture errors");
  fail_capture = false;
  Require(save().ok(), "publish QuorumKit snapshot through braft CLI");
  Require(save().ok() && captures == 2, "skip capture at the current snapshot index");

  const auto snapshot_storage = root.Path() / "quorumkit" / "snapshot";
  std::optional<compat::PublishedSnapshot> original;
  Check(compat::LoadLatestSnapshot(snapshot_storage, original), "find the first snapshot");
  Require(original.has_value(), "published first snapshot");

  StockNode stock(braft_peer, stock_path, {braft_peer, braft::PeerId(local)}, stock_state, 1200);
  const braft::Configuration cli_peers(std::vector{braft::PeerId(local)});
  const auto add = [&] { return braft::cli::add_peer(kGroup, cli_peers, braft_peer, cli); };
  Require(add().error_code() == EACCES, "deny membership requests by method");
  allow_membership = true;
  Require(braft::cli::remove_peer(kGroup, cli_peers, braft::PeerId(local), cli).error_code() == EINVAL,
          "do not remove the last voter");
  Require(add().ok(), "commit a stock braft voter through the CLI");
  stock_state.applied.WaitForData({first});
  applied.WaitForTwoVoters();

  stock.SetReadOnly(true);
  applied.WaitForReadOnly(true);
  RunCommand(
      *replica,
      [first_term](auto& driver, auto now) {
        quorumkit::raft::LogPosition position;
        const auto error = driver.Submit(now, first_term, "read-only", position);
        return error == std::errc::read_only_file_system ? std::error_code{}
                                                         : std::make_error_code(std::errc::state_not_recoverable);
      },
      "reject a write when the stock voter is read-only");
  stock.SetReadOnly(false);
  applied.WaitForReadOnly(false);

  brpc::Channel channel;
  brpc::ChannelOptions options;
  options.timeout_ms = cli.timeout_ms;
  options.max_retry = 0;
  Require(channel.Init(runtime->Address().c_str(), &options) == 0, "connect to the leader CLI");

  brpc::Controller controller;
  braft::RemovePeerRequest remove;
  remove.set_group_id(kGroup);
  remove.set_leader_id(local);
  remove.set_peer_id(braft_peer.to_string());
  braft::RemovePeerResponse removed;
  braft::CliService_Stub(&channel).remove_peer(&controller, &remove, &removed, nullptr);
  Require(!controller.Failed(), "remove the stock voter");
  Require(removed.old_peers_size() == 2 && removed.old_peers(0) == local &&
              removed.old_peers(1) == braft_peer.to_string() && removed.new_peers_size() == 1 &&
              removed.new_peers(0) == local,
          "report old and new voters");

  const braft::Configuration both(std::vector{braft::PeerId(local), braft_peer});
  Require(braft::cli::change_peers(kGroup, cli_peers, both, cli).ok(), "replace the voter list through the CLI");
  applied.WaitForTwoVoters();
  auto reader = compat::SnapshotFiles::Open(original->directory, {.reader_id = 42}, error);
  Check(error, "pin the old snapshot");
  Require(save().ok() && captures == 3, "publish a snapshot with the new voters");
  Require(skipped.wait_for(kWait) == std::future_status::ready, "report the pinned snapshot");
  const auto pin = skipped.get();
  Require(pin.busy_generations == 1 && pin.remaining_bytes >= first.size() && !pin.removed_files,
          "keep the whole snapshot for the reader");
  Require(std::filesystem::exists(original->directory / "state"), "serve the previous snapshot");

  // A directory error during the retry must not mark this cut complete.
  // Remove the bad name only after the owner has reported the failure.
  const auto stray = snapshot_storage / "snapshot_incomplete";
  Require(std::filesystem::create_directory(stray), "interrupt the next directory scan");
  Require(failed_pass.wait_for(kWait) == std::future_status::ready, "report the directory error");
  Require(failed_pass.get() == std::errc::illegal_byte_sequence, "reject the malformed snapshot name");
  Require(std::filesystem::remove(stray), "restore the snapshot directory");

  reader.reset();
  Require(cleaned.wait_for(kWait) == std::future_status::ready, "retry pruning after reader close");
  const auto pass = cleaned.get();
  Require(pass.active_index == pin.active_index && pass.removed_files == 2 && !pass.busy_generations &&
              !pass.remaining_bytes && captures == 3,
          "remove the old manifest and state without another snapshot");

  const auto transfer = [&](const auto& peer) { return braft::cli::transfer_leader(kGroup, cli_peers, peer, cli); };
  Require(transfer(braft_peer).error_code() == EACCES, "deny transfer requests by method");
  allow_transfer = true;
  Require(!transfer(braft::PeerId("127.0.0.1:9:9")).ok(), "reject transfer to a nonvoter");
  Require(transfer(braft_peer).ok(), "transfer to stock braft through the CLI");
  const auto stock_term = stock_state.applied.WaitForLeader();
  Require(stock_term > first_term, "check transferred term");

  const auto set_read_only = [&](bool value) {
    RunCommand(*replica, [value](auto& driver, auto) { return driver.SetReadOnly(value); }, "set replica read-only");
  };
  set_read_only(true);
  stock.WaitForReadOnly(true);
  set_read_only(false);
  stock.WaitForReadOnly(false);

  const std::string second("stock\0write", 11);
  stock.Submit(stock_term, second);
  stock_state.applied.WaitForData({first, second});
  applied.WaitForData({first, second});
  RunCommand(*replica, [](auto&, auto) { return std::error_code{}; }, "wait for the follower view");
  Require(QueryLeader(runtime->Address(), kGroup, local, error) == braft_peer.to_string() && !error,
          "query the leader from a follower after transfer");
  replica->RequestStop();
  replica->Join();
  Require(!QueryLeader(runtime->Address(), kGroup, local, error) && error == std::errc::no_such_file_or_directory,
          "remove the CLI route on stop");

  std::optional<compat::PublishedSnapshot> latest;
  Check(compat::LoadLatestSnapshot(snapshot_storage, latest), "find the snapshot with the new voters");
  Require(latest && latest->manifest.index > original->manifest.index, "keep the latest snapshot");
  Require(!std::filesystem::exists(original->directory), "prune the superseded snapshot");
}

void OverlapAppendsToStock() {
  TempDirectory root;
  StockServer server;
  const auto stock_peer = server.Peer();
  const braft::PeerId local_peer("127.0.0.1:1:7");
  const auto stock_dir = root.Path() / "stock";
  std::filesystem::create_directory(stock_dir);
  StockState stock_state;
  StockNode stock(stock_peer, stock_dir, {local_peer, stock_peer}, stock_state, 5000);

  const auto shim_dir = root.Path() / "quorumkit";
  for (const auto* directory : {"raft_meta", "log", "snapshot"}) {
    std::filesystem::create_directories(shim_dir / directory);
  }

  std::error_code error;
  std::vector<std::string> applied;
  auto driver = compat::Driver::Open(
      {.data_directory = shim_dir,
       .group_id = kGroup,
       .local_peer = local_peer.to_string(),
       .snapshot_voters = {.peers = {local_peer.to_string(), stock_peer.to_string()}, .old_peers = {}}},
      {.election_timeout_ms = 100,
       .election_jitter_ms = 0,
       .heartbeat_ms = 10,
       .max_append_flights = 3,
       .max_pending_append_entries = 2},
      0,
      [&](auto, const auto& entry) {
        if (entry.type == compat::EntryType::kData) {
          applied.push_back(entry.payload);
        }

        return std::error_code{};
      },
      error);
  Check(error, "open pipelined leader");

  brpc::Channel channel;
  brpc::ChannelOptions options;
  options.timeout_ms = 2000;
  options.max_retry = 0;
  Require(channel.Init(stock_peer.addr, &options) == 0, "dial stock follower");
  const auto send = [&](const auto& request) {
    Require(request.token.peer == stock_peer.to_string(), "send to the stock voter");
    compat::RpcPacket reply;
    Check(compat::detail::CallRpc(channel, request.token.method, request.packet, reply), "send to stock braft");
    return reply;
  };
  const auto pump = [&](auto now) {
    for (int round = 0; round < 12; ++round) {
      const auto requests = driver->TakeRequests();
      if (requests.empty()) {
        return;
      }

      for (const auto& request : requests) {
        Check(driver->Complete(now, request.token, send(request)), "complete stock reply");
      }
    }

    Require(false, "drain the stock requests");
  };

  Check(driver->Tick(100), "campaign against stock braft");
  pump(100);
  compat::ReplicaView view;
  Check(driver->GetView(view), "read leader state");
  Require(view.leader_ready, "commit the leader barrier with stock braft");

  const std::vector<std::string> payloads{"one", "two", "three"};
  quorumkit::raft::LogPosition last;
  for (const auto& data : payloads) {
    Check(driver->Submit(100, view.status.hard_state.term, data, last), "queue pipelined entry");
  }

  const auto check_append = [](const auto& request, uint64_t prev, const std::string& data) {
    braft::AppendEntriesRequest append;
    Require(request.token.method == compat::RpcMethod::kAppendEntries && append.ParseFromString(request.packet.body) &&
                append.entries_size() == 1 && std::cmp_equal(append.prev_log_index(), prev) &&
                request.packet.attachment == data,
            "check the data flight range and payload");
  };

  const auto first = driver->TakeRequests();
  Require(first.size() == 2, "two data flights fill the entry budget");
  check_append(first[0], last.index - 3, payloads[0]);
  check_append(first[1], last.index - 2, payloads[1]);
  const auto first_reply = send(first[0]);
  const auto second_reply = send(first[1]);
  Require(applied.empty(), "do not apply until the leader receives a match");
  Check(driver->Complete(100, first[1].token, second_reply), "process the later stock reply first");
  Require(applied == std::vector<std::string>{"one", "two"}, "apply through the later reply");

  Check(driver->Tick(110), "schedule the next append");
  const auto rest = driver->TakeRequests();
  Require(rest.size() == 1, "use the free entry slot for the next append");
  check_append(rest.front(), last.index - 1, payloads[2]);
  Check(driver->Complete(110, rest.front().token, send(rest.front())), "complete the third append");
  Check(driver->Complete(110, first[0].token, first_reply), "process the delayed stock reply");
  Require(applied == payloads && driver->AppliedIndex() == last.index, "do not apply the old reply again");

  Check(driver->Tick(120), "advertise the final commit index");
  pump(120);
  stock_state.applied.WaitForData(payloads);
}

void StockCliClient(const char* fixture) {
  class EmptyState final : public StockState {
   public:
    void on_snapshot_save(braft::SnapshotWriter*, braft::Closure* done) override {
      captured = true;
      done->Run();
    }

    std::atomic<bool> captured = false;
  };

  TempDirectory primary_directory;
  TempDirectory secondary_directory;
  StockServer primary;
  StockServer secondary;
  EmptyState primary_app;
  StockState secondary_app;
  const auto a = primary.Peer();
  const auto b = secondary.Peer();
  StockNode first(a, primary_directory.Path(), {a}, primary_app, 250, true);
  StockNode second(b, secondary_directory.Path(), {}, secondary_app, 250, true);
  const auto term = primary_app.applied.WaitForLeader();

  RunChild(fixture, {"add", kGroup, a.to_string(), b.to_string()});
  RunChild(fixture, {"snapshot", kGroup, a.to_string(), a.to_string()});
  Require(primary_app.captured, "capture stock braft snapshot through the shim client");
  RunChild(fixture, {"transfer", kGroup, a.to_string(), b.to_string()});
  const auto next_term = secondary_app.applied.WaitForLeader(term);

  RunChild(fixture, {"remove", kGroup, b.to_string(), a.to_string()});
  RunChild(fixture, {"change", kGroup, b.to_string(), a.to_string(), b.to_string()});
  second.Submit(next_term, "after CLI commands");
  primary_app.applied.WaitForData({"after CLI commands"});
  secondary_app.applied.WaitForData({"after CLI commands"});
}

void StockCliReset(const char* fixture) {
  TempDirectory directory;
  StockServer server;
  StockServer offline;
  StockState app;
  const auto local = server.Peer();
  StockNode node(local, directory.Path(), {local, offline.Peer()}, app, 250, true);

  RunChild(fixture, {"reset", kGroup, local.to_string(), local.to_string()});
  const auto term = app.applied.WaitForLeader();
  node.Submit(term, "after forced reset");
  app.applied.WaitForData({"after forced reset"});
}

}  // namespace stock_test

int main(int argc, char** argv) {
  using namespace stock_test;

  try {
    logging::SetMinLogLevel(logging::BLOG_WARNING);
    Require(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_enable_leader_lease", "false").empty(),
            "disable braft leader leases");

    if (argc == 6 && std::string_view(argv[1]) == "snapshot-voter") {
      const braft::PeerId north(argv[3]), south(argv[4]);
      StockServer server(south.addr);
      compat::test::SnapshotVoter{}.Run(argv[2], north, south, argv[5]);
      return 0;
    }

    if (argc == 3 && std::string_view(argv[1]) == "node-handoff") {
      NodeHandoff(argv[2]);
      return 0;
    }

    if (argc == 3 && std::string_view(argv[1]) == "snapshot-handoff") {
      SnapshotHandoff(argv[0], argv[2]);
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "learner-term") {
      TempDirectory root;
      StockServer north, south;
      const int result = compat::test::LearnerTerm{}.Run(root.Path(), north.Peer(), south.Peer());

      // Stock braft queues the catch-up callback before updating the
      // term. If that callback takes the node lock first, it reports
      // ECATCHUP. If step_down takes it first, it reports EPERM.
      Require(result == braft::ECATCHUP || result == EPERM, "unexpected learner failure");
      return 0;
    }

    if (argc == 5 && std::string_view(argv[1]) == "callback-voter") {
      const braft::PeerId peer(argv[3]);
      StockServer server(peer.addr);
      quorumkit::braft::test::CallbackVoter{}.Run(argv[2], peer, argv[4]);
      return 0;
    }

    if (argc == 5 && std::string_view(argv[1]) == "first-voter") {
      const braft::PeerId peer(argv[3]);
      StockServer server(peer.addr);
      quorumkit::braft::test::FirstVoter{}.Run(argv[2], peer, std::string_view(argv[4]) == "create");
      return 0;
    }

    if (argc == 3 && (std::string_view(argv[1]) == "first-voter-handoff" || std::string_view(argv[1]) == "fail" ||
                      std::string_view(argv[1]) == "drain")) {
      // Each pair gets a clean disk. Switch Node libraries only after the
      // writer has exited so neither process can help the other recover.
      const bool first = std::string_view(argv[1]) == "first-voter-handoff";
      const auto voter = first ? "first-voter" : "callback-voter";
      for (auto writer : {argv[0], argv[2]}) {
        for (auto reader : {argv[0], argv[2]}) {
          TempDirectory root;
          const auto peer = StockServer{}.Peer().to_string();
          RunChild(writer, {voter, root.Path().string(), peer, first ? "create" : argv[1]});
          RunChild(reader, {voter, root.Path().string(), peer, "reopen"});
        }
      }
      return 0;
    }

    if (argc == 3 && std::string_view(argv[1]) == "cli-client") {
      StockCliClient(argv[2]);
      StockCliReset(argv[2]);
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "shared-groups") {
      SharedGroups();
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "peer-addresses") {
      RouteSamePeerOnBothAddressFamilies();
      DownloadSnapshot(SnapshotDownload::kIPv4Egress);
      DownloadSnapshot(SnapshotDownload::kIPv6Egress);
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "snapshot-timer") {
      ObserveCapture();
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "snapshot-stop") {
      DownloadSnapshot(SnapshotDownload::kStop);
      DownloadSnapshot(SnapshotDownload::kStopWaiting);
      DownloadSnapshot(SnapshotDownload::kFailWaiting);
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "overlap-appends") {
      OverlapAppendsToStock();
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "snapshot-retry") {
      DownloadSnapshot(SnapshotDownload::kRetry);
      DownloadSnapshot(SnapshotDownload::kExpire);
      DownloadSnapshot(SnapshotDownload::kTooLarge);
      DownloadSnapshot(SnapshotDownload::kLocalLimit);
      return 0;
    }

    if (argc == 3 && std::string_view(argv[1]) == "copy-stock-snapshot") {
      CopyStockSnapshot(argv[2]);
      return 0;
    }

    if (argc == 3 && std::string_view(argv[1]) == "round-trip-stock-snapshot") {
      CopyStockSnapshot(argv[2], argv[0]);
      return 0;
    }

    if (argc == 4 && std::string_view(argv[1]) == "copy-snapshot-fixture") {
      CopySnapshotFixture(argv[2], argv[3]);
      return 0;
    }

    if (argc == 3 && std::string_view(argv[1]) == "bootstrap-handoff") {
      BootstrapHandoff(argv[2]);
      return 0;
    }

#ifdef QUORUMKIT_BRAFT_MERGED_META
    if (argc == 3 && std::string_view(argv[1]) == "bootstrap-merged-meta-handoff") {
      return BootstrapSharedMetadataHandoff(argv[2], false);
    }

    if (argc == 3 && std::string_view(argv[1]) == "bootstrap-mixed-meta-handoff") {
      return BootstrapSharedMetadataHandoff(argv[2], true);
    }

    if (argc == 5) {
      const std::string_view mode = argv[1];
      Require(mode == "stock-merged" || mode == "stock-mixed", "unknown metadata scenario");
      WriteStockMetadata(argv[2], argv[3], std::stoull(argv[4]), mode == "stock-mixed");
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "merged-meta-handoff") {
      if (!HasStockMetadata("local-merged")) {
        return kStockMetadataUnavailable;
      }

      MergedMetaHandoff(argv[0]);
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "mixed-meta-handoff") {
      if (!HasStockMetadata("local-mixed")) {
        return kStockMetadataUnavailable;
      }

      MixedMetaHandoff(argv[0]);
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "mixed-meta-recovery") {
      RecoverMixedMeta();
      return 0;
    }
#endif

    if (argc == 2 && std::string_view(argv[1]) == "rolling-handoff") {
      RollingHandoff();
    } else {
      Require(argc == 1, "unknown interop scenario");
      VoteDisruptionWireFields();
      ConflictHintWireField();
      TransferReleaseWireField();
      LimitServedSnapshotBytes();
      ServeExternalSnapshot();
      AttachListener();
      AuthenticateRaftAndSnapshot();
      ReserveRouteBeforePrepare();
      LimitWaitingRpcBytes();
      ReadOnlyWhenQueueFull();
      CloseSnapshotBackendOnStop();
      VoterChangeCompletion();
      MixedPeers();
      DiskHandoff();
    }
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
