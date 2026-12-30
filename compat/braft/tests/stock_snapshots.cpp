#include "quorumkit/braft/segment_log.hpp"
#include "stock_fixture.hpp"

namespace stock_test {

// The timer fails on its first attempt. Will the next tick save the fee
// without another command? A later manual save at the same cut can skip.
void ObserveCapture() {
  using Replica = compat::LiveReplica;
  using Outcome = Replica::CaptureOutcome;
  using Trigger = Replica::CaptureTrigger;
  TempDirectory root;
  std::error_code ec;
  auto runtime =
      compat::LiveRuntime::Start({.listen = "127.0.0.1:0", .authorize = [](auto, const auto&) { return true; }}, ec);
  Check(ec, "start the snapshot timer runtime");
  const auto local = runtime->Address() + ":7";

  std::promise<Replica::CaptureResult> failed, saved, skipped;
  std::promise<std::error_code> done;
  auto reply = done.get_future();
  auto failure = failed.get_future();
  auto success = saved.get_future();
  auto manual = skipped.get_future();
  std::atomic<unsigned> attempts = 0;
  const auto capture = [&](const auto& path, auto& files) {
    if (++attempts == 1) {
      return std::make_error_code(std::errc::no_space_on_device);
    }

    std::ofstream book(path / "fees");
    book << "7";
    book.close();
    files.push_back({.name = "fees", .user_meta = {}, .source = {}, .checksum = {}});
    return book ? std::error_code{} : std::make_error_code(std::errc::io_error);
  };

  const auto observe = [&](const Replica::CaptureResult& result) {
    if (result.trigger == Trigger::kManual) {
      skipped.set_value(result);
    } else if (result.outcome == Outcome::kFailed) {
      failed.set_value(result);
    } else if (result.outcome == Outcome::kSaved) {
      saved.set_value(result);
    }
  };

  Applied applied;
  const Replica::Options options{.replica = {.data_directory = root.Path(),
                                             .group_id = kGroup,
                                             .local_peer = local,
                                             .snapshot_voters = {.peers = {local}, .old_peers = {}}},
                                 .snapshot_interval_ms = 50,
                                 .snapshot_min_index_gap = 2};
  const Replica::Callbacks callbacks{.apply =
                                         [&](auto, const auto& entry) {
                                           if (entry.type == compat::EntryType::kData) applied.Append(entry.payload);
                                           return std::error_code{};
                                         },
                                     .load = {},
                                     .capture = capture,
                                     .view = [&](const auto& view) { applied.Observe(view); },
                                     .failed = {},
                                     .captured = observe};
  auto replica = Replica::Open(runtime, options, callbacks, ec);
  Check(ec, "open the voter with periodic capture");
  const auto term = applied.WaitForLeader();
  Submit(*replica, term, "7");
  applied.WaitForData({"7"});

  Require(failure.wait_for(kWait) == std::future_status::ready, "report the periodic capture error");
  const auto error = failure.get();
  Require(error.error == std::errc::no_space_on_device && !error.cut, "keep the file error without claiming a cut");
  Require(success.wait_for(kWait) == std::future_status::ready, "retry the capture at the next interval");
  const auto published = success.get();
  Require(!published.error && published.cut && published.cut->term == term && published.cut->index == 2,
          "report the actual cut after publishing the fee");

  Require(replica->SaveSnapshot([&](auto error) { done.set_value(error); }), "queue the manual save");
  Require(reply.wait_for(kWait) == std::future_status::ready && !reply.get(), "preserve manual success on a skip");
  Require(manual.wait_for(0s) == std::future_status::ready, "report the skip before the manual reply");
  const auto skip = manual.get();
  Require(skip.outcome == Outcome::kSkipped && !skip.error && skip.cut && skip.cut->term == term &&
              skip.cut->index == 2 && attempts == 2,
          "leave the cut alone below the threshold");
}

void LimitServedSnapshotBytes() {
  TempDirectory root;
  constexpr std::string_view payload = "snapshot payload";
  std::error_code ec;
  const compat::SnapshotManifest manifest{.index = 3, .term = 2, .peers = {"127.0.0.1:8001:0"}};
  auto publication = compat::StagedSnapshot::CaptureLocal(
      root.Path(), manifest,
      [&](const auto& directory, auto& entries) {
        std::ofstream file(directory / "state");
        file << payload;
        file.close();
        entries.push_back({.name = "state", .user_meta = {}, .source = {}, .checksum = {}});
        return file ? std::error_code{} : std::make_error_code(std::errc::io_error);
      },
      ec);
  Check(ec, "capture snapshot for rate limit");
  Check(publication->Publish(), "publish snapshot for rate limit");

  std::atomic<std::size_t> limit = 2;
  std::atomic<std::size_t> calls = 0;
  std::atomic<std::size_t> returned = 0;
  auto quota = std::make_shared<const compat::SnapshotRateLimit>(
      compat::SnapshotRateLimit{.reserve =
                                    [&](auto requested) {
                                      ++calls;
                                      return std::min(limit.load(), requested);
                                    },
                                .return_unused = [&](auto reserved, auto used, auto) { returned += reserved - used; }});
  auto endpoint = compat::RpcEndpoint::Listen("127.0.0.1:0", 2, [](auto, const auto&) { return true; }, ec);
  Check(ec, "listen for snapshot reads");
  compat::SnapshotExport offer;
  const auto address = endpoint->Address();
  Check(endpoint->Export({.directory = publication->Directory(), .manifest = manifest}, address, offer, quota),
        "export snapshot with a shared rate limit");
  compat::RemoteSnapshotReader reader;
  Check(compat::ParseSnapshotUri(offer.uri, reader), "decode reader ID");

  brpc::Channel channel;
  brpc::ChannelOptions options;
  options.protocol = "baidu_std";
  options.max_retry = 0;
  options.timeout_ms = 1000;
  Require(channel.Init(address.c_str(), &options) == 0, "connect to the snapshot reader");
  const auto get = [&](const char* filename, int64_t offset, bool partial) {
    braft::GetFileRequest request;
    request.set_reader_id(reader.reader_id);
    request.set_filename(filename);
    request.set_offset(offset);
    request.set_count(4);
    request.set_read_partly(partial);
    using Result = std::pair<std::error_code, compat::RpcPacket>;
    auto promise = std::make_shared<std::promise<Result>>();
    auto done = promise->get_future();
    compat::SendRpc(channel, compat::RpcMethod::kGetFile, {.body = request.SerializeAsString(), .attachment = {}},
                    [promise](auto error, auto packet) { promise->set_value({error, std::move(packet)}); });
    Require(done.wait_for(kWait) == std::future_status::ready, "wait for the file reply");
    return done.get();
  };

  Require(get("state", 0, false).first == std::errc::resource_unavailable_try_again && calls == 1 && returned == 2,
          "return the unused budget on an indivisible read");
  const auto [read_error, packet] = get("state", 1, true);
  Check(read_error, "read with a partial budget");
  braft::GetFileResponse response;
  Require(response.ParseFromString(packet.body) && response.read_size() == 2 && !response.eof(),
          "report the partial chunk size");
  std::vector<compat::FilePiece> pieces;
  Check(compat::DecodeFilePieces(packet.attachment, 1, 2, pieces), "decode the partial chunk");
  Require(pieces.size() == 1 && pieces[0].offset == 1 && pieces[0].data == payload.substr(1, 2),
          "read the requested offset");
  Require(calls == 2 && returned == 2, "charge the bytes read");

  limit = 0;
  Require(get("state", 3, true).first == std::errc::resource_unavailable_try_again, "deny a read with no budget");
  Check(get("__raft_snapshot_meta", 0, true).first, "serve the manifest without reserving bytes");
  Require(calls == 3 && returned == 2, "limit only file payloads");
}

void ServeExternalSnapshot() {
  std::atomic<bool> allow = false;
  std::atomic<unsigned> opens = 0;
  std::error_code ec;
  auto runtime = compat::LiveRuntime::Start(
      {.listen = "127.0.0.1:0",
       .authorize = [&](auto method, const auto&) { return allow && method == compat::RpcMethod::kGetFile; }},
      ec);
  Check(ec, "listen for caller-owned snapshot reads");

  const compat::SnapshotManifest manifest{.index = 4,
                                          .term = 2,
                                          .peers = {"127.0.0.1:8001:0"},
                                          .old_peers = {},
                                          .files = {{.name = "state", .user_meta = {}, .source = {}, .checksum = {}}}};
  auto data = std::make_shared<const std::string>("state");
  std::weak_ptr<const std::string> pinned = data;
  compat::SnapshotExport offer;
  const auto address = runtime->Address();
  Check(runtime->ExportSnapshot(
            manifest,
            [data, &opens](auto name, auto& file) {
              if (name != "state") {
                return std::make_error_code(std::errc::no_such_file_or_directory);
              }

              ++opens;
              file = {.size = data->size(), .read = [data](auto offset, auto out) {
                        std::ranges::copy(std::string_view(*data).substr(offset, out.size()), out.begin());
                        return std::error_code{};
                      }};
              return std::error_code{};
            },
            address, offer),
        "export caller-owned snapshot files");
  data.reset();
  Require(!pinned.expired(), "keep the caller's image while advertised");
  compat::RemoteSnapshotReader source;
  Check(compat::ParseSnapshotUri(offer.uri, source), "parse caller-owned reader URI");

  brpc::ChannelOptions options;
  options.protocol = "baidu_std";
  options.max_retry = 0;
  options.timeout_ms = 1000;
  brpc::Channel channel;
  Require(channel.Init(address.c_str(), &options) == 0, "connect to the caller-owned reader");
  const auto get = [&](const char* filename, compat::RpcPacket& response) {
    braft::GetFileRequest request;
    request.set_reader_id(source.reader_id);
    request.set_filename(filename);
    request.set_offset(0);
    request.set_count(8);
    return compat::detail::CallRpc(channel, compat::RpcMethod::kGetFile,
                                   {.body = request.SerializeAsString(), .attachment = {}}, response);
  };

  compat::RpcPacket response;
  Require(get("state", response) == std::errc::permission_denied && opens == 0,
          "check access policy before opening a file");
  allow = true;
  Check(get("state", response), "read a caller-owned file");
  braft::GetFileResponse decoded;
  Require(decoded.ParseFromString(response.body) && decoded.read_size() == 5 && decoded.eof() && opens == 1,
          "report the caller-owned read size");
  std::vector<compat::FilePiece> pieces;
  Check(compat::DecodeFilePieces(response.attachment, 0, 5, pieces), "decode caller-owned contents");
  Require(pieces.size() == 1 && pieces[0].data == "state", "preserve caller-owned bytes");

  offer.reader.reset();
  Require(get("state", response) == std::errc::no_such_file_or_directory && opens == 1,
          "stop new reads after closing the offer");
  runtime.reset();
  Require(pinned.expired(), "release the caller's image");
}

void DownloadSnapshot(SnapshotDownload scenario) {
  TempDirectory root;
  const auto source = root.Path() / "source";
  const auto destination = root.Path() / "replica";
  std::filesystem::create_directory(source);

  struct PendingFile {
    compat::RpcPacket packet;
    compat::RpcReply reply;
  };

  std::promise<PendingFile> pending;
  auto requested = pending.get_future();
  std::unique_ptr<compat::SnapshotFiles> reader;
  std::atomic<const compat::SnapshotFiles*> active_reader = nullptr;
  std::atomic<int> chunk_attempts = 0;
  std::atomic<int> reservations = 0;
  const bool local_limit = scenario == SnapshotDownload::kLocalLimit;
  const bool ipv4_egress = scenario == SnapshotDownload::kIPv4Egress;
  const bool restrict_egress = ipv4_egress || scenario == SnapshotDownload::kIPv6Egress;
  std::atomic<int> file_calls = 0;
  auto files = compat::MakeFileRpcService([&](auto, auto packet, auto reply) {
    ++file_calls;
    braft::GetFileRequest request;
    if (!request.ParseFromString(packet.body)) {
      reply(std::make_error_code(std::errc::invalid_argument), {});
      return;
    }

    if (request.filename() == "state" && !restrict_egress) {
      if (local_limit) {
        ++chunk_attempts;
        if (request.count() != 2) {
          reply(std::make_error_code(std::errc::invalid_argument), {});
          return;
        }
      } else if (request.offset() == 4) {
        const auto attempt = ++chunk_attempts;
        if (scenario == SnapshotDownload::kExpire || (scenario == SnapshotDownload::kRetry && attempt == 1)) {
          reply(std::make_error_code(std::errc::resource_unavailable_try_again), {});
        } else {
          pending.set_value({std::move(packet), std::move(reply)});
        }
        return;
      }
    }

    compat::RpcPacket response;
    const auto* open = active_reader.load();
    const auto ec = open ? open->GetFile(packet, response) : std::make_error_code(std::errc::no_such_file_or_directory);
    reply(ec, std::move(response));
  });

  brpc::Server server;
  Require(server.AddService(files.get(), brpc::SERVER_DOESNT_OWN_SERVICE) == 0, "attach the snapshot source");
  brpc::ServerOptions server_options;
  server_options.has_builtin_services = false;
  if (restrict_egress) {
    for (int attempt = 0; attempt < 8 && !server.IsRunning(); ++attempt) {
      const auto listen = ReserveDualStackAddress();
      (void)server.Start(listen.c_str(), &server_options);
    }
  } else {
    (void)server.Start("127.0.0.1:0", &server_options);
  }

  Require(server.IsRunning(), "start the snapshot source");
  const std::string listen = butil::endpoint2str(server.listen_address()).c_str();
  const auto port = listen.substr(listen.find_last_of(':'));
  const auto address = "127.0.0.1" + port;
  const auto ipv6 = "[::1]" + port;
  const auto sender = restrict_egress ? "192.0.2.4:8100:7" : address + ":7";
  const compat::SnapshotManifest manifest{.index = 3, .term = 2, .peers = {sender}};
  std::error_code error;
  auto publication = compat::StagedSnapshot::CaptureLocal(
      source, manifest,
      [](const auto& directory, auto& entries) {
        std::ofstream file(directory / "state");
        file << "snapshot payload";
        file.close();
        entries.push_back({.name = "state", .user_meta = {}, .source = {}, .checksum = {}});
        return file ? std::error_code{} : std::make_error_code(std::errc::io_error);
      },
      error);
  Check(error, "capture source snapshot");
  Check(publication->Publish(), "publish source snapshot");
  reader = compat::SnapshotFiles::Open(publication->Directory(), {.reader_id = 1}, error);
  Check(error, "open the snapshot reader");
  active_reader.store(reader.get());

  compat::LiveRuntime::Options runtime_options{.listen = "127.0.0.1:0",
                                               .authorize = [](auto, const auto&) { return true; }};
  if (restrict_egress) {
    using Family = compat::LiveRuntime::OutboundFamily;
    runtime_options.outbound_family = ipv4_egress ? Family::kIPv4 : Family::kIPv6;
    runtime_options.resolve_peer = [&](auto group, auto peer) {
      return group == kGroup && peer == sender ? std::vector<std::string>{address, ipv6} : std::vector<std::string>{};
    };
  }

  auto runtime = compat::LiveRuntime::Start(std::move(runtime_options), error);
  Check(error, "start the receiver runtime");
  const auto receiver = runtime->Address() + ":7";
  const bool expire = scenario == SnapshotDownload::kExpire;
  const bool too_large = scenario == SnapshotDownload::kTooLarge;
  const bool fail_waiting = scenario == SnapshotDownload::kFailWaiting;
  const bool stall = fail_waiting || scenario == SnapshotDownload::kStopWaiting;
  const auto failure = std::make_error_code(std::errc::io_error);
  std::promise<void> waiting;
  auto throttled = waiting.get_future();
  std::shared_ptr<const compat::SnapshotRateLimit> budget;
  if (local_limit) {
    budget = std::make_shared<const compat::SnapshotRateLimit>(
        compat::SnapshotRateLimit{.reserve = [&](auto) -> std::size_t { return ++reservations == 1 ? 0 : 2; }});
  } else if (stall) {
    budget = std::make_shared<const compat::SnapshotRateLimit>(
        compat::SnapshotRateLimit{.reserve = [](auto) { return 0; },
                                  .retry_delay =
                                      [&] {
                                        waiting.set_value();
                                        return std::chrono::milliseconds(60000);
                                      }});
  }

  const compat::LiveReplica::Options options{
      .replica = {.data_directory = destination,
                  .group_id = kGroup,
                  .local_peer = receiver,
                  .snapshot_voters = {.peers = {sender}, .old_peers = {}}},
      .download = {.chunk_bytes = 4, .max_snapshot_bytes = too_large ? 3u : 1024u, .rate_limit = budget},
      .rpc_timeout_ms = expire ? 500 : 10000,
      .install_timeout_ms = expire ? 500 : 120000};
  std::atomic<int> restored = 0;
  std::atomic<unsigned> errors = 0;
  std::atomic<bool> reported = false;
  const auto expected = expire      ? std::errc::timed_out
                        : too_large ? std::errc::file_too_large
                                    : std::errc::address_family_not_supported;
  const compat::LiveReplica::Callbacks callbacks{
      .apply = [&](auto, const auto&) { return fail_waiting ? failure : std::error_code{}; },
      .load =
          [&](const auto& directory, const auto&) {
            std::ifstream file(directory / "state");
            const std::string bytes{std::istreambuf_iterator<char>(file), {}};
            if (bytes != "snapshot payload") {
              return std::make_error_code(std::errc::illegal_byte_sequence);
            }

            ++restored;
            return std::error_code{};
          },
      .capture = {},
      .view = {},
      .failed = {},
      .download_failed =
          [&](auto position, auto ec) {
            reported = position.index == 3 && position.term == 2 && ec == expected;
            ++errors;
          }};
  auto replica = compat::LiveReplica::Open(runtime, options, callbacks, error);
  Check(error, "open the snapshot receiver");

  brpc::ChannelOptions client_options;
  client_options.protocol = "baidu_std";
  client_options.max_retry = 0;
  client_options.timeout_ms = 10000;
  brpc::Channel channel;
  Require(channel.Init(runtime->Address().c_str(), &client_options) == 0, "connect to the snapshot receiver");
  const auto send_install = [&](const std::string& source_address) {
    compat::RpcPacket install;
    Check(compat::EncodeInstallSnapshot({.group_id = kGroup,
                                         .server_id = sender,
                                         .peer_id = receiver,
                                         .term = 2,
                                         .snapshot = manifest,
                                         .uri = "remote://" + source_address + "/1"},
                                        install),
          "encode snapshot offer");
    using InstallReply = std::pair<std::error_code, compat::RpcPacket>;
    auto reply = std::make_shared<std::promise<InstallReply>>();
    auto installed = reply->get_future();
    compat::SendRpc(channel, compat::RpcMethod::kInstallSnapshot, std::move(install),
                    [reply](auto ec, auto packet) { reply->set_value({ec, std::move(packet)}); });
    return installed;
  };
  auto installed = send_install(restrict_egress ? "192.0.2.5:8100" : address);
  const auto wait_for_install = [&] {
    Require(installed.wait_for(kWait) == std::future_status::ready, "wait for the snapshot install reply");
    return installed.get();
  };

  const auto storage = destination / "snapshot";
  if (restrict_egress) {
    Require(wait_for_install().first == std::errc::invalid_argument && file_calls == 0,
            "deny a reader outside the sender's routes");
    installed = send_install(ipv4_egress ? ipv6 : address);
    const auto [error, packet] = wait_for_install();
    Check(error, "reply to an offer outside the outbound family");
    braft::InstallSnapshotResponse response;
    Require(response.ParseFromString(packet.body) && !response.success() && file_calls == 0,
            "make no file requests outside the outbound family");
    Require(errors == 1 && reported, "identify the refused file route and offered cut");

    installed = send_install(ipv4_egress ? address : "[0:0:0:0:0:0:0:1]" + port);
    const auto [allowed_error, allowed_packet] = wait_for_install();
    Check(allowed_error, "install from an address in the sender's routes");
    Require(response.ParseFromString(allowed_packet.body) && response.success() && restored == 1 && file_calls > 0,
            "fetch files from the allowed address of the same peer");
    return;
  }

  if (local_limit) {
    const auto [ec, packet] = wait_for_install();
    Check(ec, "finish the locally throttled install");
    braft::InstallSnapshotResponse response;
    Require(response.ParseFromString(packet.body) && response.success() && restored == 1,
            "restore a snapshot read with a local byte budget");
    Require(chunk_attempts == 8 && reservations == chunk_attempts + 1, "wait for local bytes before sending a request");
    return;
  }

  if (expire || too_large) {
    const auto [ec, packet] = wait_for_install();
    Check(ec, "finish the refused snapshot install");
    braft::InstallSnapshotResponse response;
    Require(response.ParseFromString(packet.body) && !response.success(), "refuse an incomplete snapshot");
    Require(errors == 1 && reported, "report the download error and offered cut before replying");
    Require((!expire || chunk_attempts > 0) && restored == 0 && std::filesystem::is_empty(storage),
            "drop the failed stage without activating the image");
    return;
  }

  std::optional<PendingFile> request;
  if (stall) {
    Require(throttled.wait_for(kWait) == std::future_status::ready, "wait for the snapshot retry delay");
  } else {
    Require(requested.wait_for(kWait) == std::future_status::ready, "wait for the snapshot payload request");
    request = requested.get();
  }

  const bool staged = !std::filesystem::is_empty(storage);
  const auto release_file_reply = [&] {
    compat::RpcPacket response;
    const auto file_error = reader->GetFile(request->packet, response);
    request->reply(file_error, std::move(response));
  };

  if (scenario == SnapshotDownload::kRetry) {
    release_file_reply();
    Require(staged, "keep the staged snapshot while fetching payload");
    Require(chunk_attempts == 2, "retry the throttled payload offset");
    const auto [ec, packet] = wait_for_install();
    Check(ec, "finish the snapshot install");
    braft::InstallSnapshotResponse installed_snapshot;
    Require(installed_snapshot.ParseFromString(packet.body) && installed_snapshot.success() && restored == 1,
            "restore the snapshot after the retry");
    Require(errors == 0, "a successful retry reported a failed download");
    return;
  }

  if (fail_waiting) {
    Require(staged, "keep the staged snapshot while waiting for payload");
    braft::AppendEntriesRequest append;
    append.set_group_id(kGroup);
    append.set_server_id(sender);
    append.set_peer_id(receiver);
    append.set_term(2);
    append.set_prev_log_term(0);
    append.set_prev_log_index(0);
    append.set_committed_index(1);
    auto* entry = append.add_entries();
    entry->set_term(2);
    entry->set_type(braft::ENTRY_TYPE_DATA);
    entry->set_data_len(1);

    auto done = std::make_shared<std::promise<std::error_code>>();
    auto applied = done->get_future();
    compat::SendRpc(channel, compat::RpcMethod::kAppendEntries, {.body = append.SerializeAsString(), .attachment = "x"},
                    [done](auto ec, auto) { done->set_value(ec); });
    Require(applied.wait_for(kWait) == std::future_status::ready && applied.get() == std::errc::io_error,
            "report the failed apply");
    Require(wait_for_install().first == std::errc::io_error, "fail the stalled install with the replica error");
    Require(restored == 0 && std::filesystem::is_empty(storage), "discard the snapshot on replica failure");
    return;
  }

  auto duplicate_options = options;
  duplicate_options.replica.group_id = "duplicate";
  auto duplicate = compat::LiveReplica::Open(runtime, std::move(duplicate_options), callbacks, error);
  const bool locked = !duplicate && error == std::errc::resource_unavailable_try_again;

  auto finished = std::make_shared<std::promise<void>>();
  auto stopped = finished->get_future();
  compat::LiveReplica* self = replica.get();
  replica->RequestStop([self, finished] { self->RequestStop([finished] { finished->set_value(); }); });
  const auto stop_status = stopped.wait_for(kWait);
  if (request) {
    // The server still owns its reply after the client cancels the call.
    // Finish it before any check can unwind into the server's destructor.
    release_file_reply();
  }

  Require(staged, "keep the staged snapshot while fetching payload");
  Require(locked, "keep the receiver directory locked during download");
  Require(stop_status == std::future_status::ready, "stop without waiting for the snapshot source");
  Require(wait_for_install().first == std::errc::operation_canceled, "cancel the pending install reply on stop");
  replica->Join();
  replica.reset();
  Require(restored == 0 && std::filesystem::is_empty(storage), "discard the interrupted snapshot");

  replica = compat::LiveReplica::Open(runtime, options, callbacks, error);
  Check(error, "reopen the snapshot receiver after stop");
  RunCommand(
      *replica,
      [](auto& driver, auto) {
        compat::ReplicaView view;
        if (auto ec = driver.GetView(view)) {
          return ec;
        }

        return view.snapshot.index == 0 && view.status.hard_state.term == 2
                   ? std::error_code{}
                   : std::make_error_code(std::errc::state_not_recoverable);
      },
      "recover the durable term without installing the snapshot");
}

// An abrupt exit must leave exactly one complete application file and
// no published snapshot. The receiver may have created an empty second file.
static void CheckInterrupted(const std::filesystem::path& root) {
  const auto storage = root / "snapshot";
  std::optional<compat::PublishedSnapshot> latest;
  Check(compat::LoadLatestSnapshot(storage, latest), "inspect interrupted snapshot");
  Require(!latest, "published a partial snapshot");

  unsigned saved = 0;
  for (const auto& file : std::filesystem::recursive_directory_iterator(storage)) {
    const auto name = file.path().filename();
    if ((name == "number" || name == "name") && file.file_size() > 0) {
      std::ifstream input(file.path());
      const std::string bytes{std::istreambuf_iterator<char>(input), {}};
      Require(bytes == (name == "number" ? "1042" : "Dave"), "wrong staged contents");
      ++saved;
    }
  }
  Require(saved == 1, "missed the cut between files");
}

// Inspect the disk only after the child has stopped. Both the first
// receiver and the other Node library must leave the same recovery point.
static void CheckInstalled(const std::filesystem::path& root, const std::string& north, const std::string& south) {
  compat::HardState state;
  Check(compat::LoadHardState(root / "raft_meta", state), "read receiver vote");
  Require(state.term == 5 && !state.voted_for, "changed term or vote during install");

  std::optional<compat::PublishedSnapshot> latest;
  Check(compat::LoadLatestSnapshot(root / "snapshot", latest), "read installed snapshot");
  Require(latest && latest->manifest.index == 12 && latest->manifest.term == 4 && latest->manifest.files.size() == 2,
          "wrong snapshot after restart");
  Require(latest->manifest.old_peers.empty() &&
              std::ranges::is_permutation(latest->manifest.peers, std::vector{north, south}),
          "changed voters during install");

  std::error_code ec;
  auto log = compat::SegmentLog::Open(root / "log", {}, ec);
  Check(ec, "open log after snapshot");
  Require(log && log->FirstIndex() == 13 && log->LastIndex() == 13, "wrong log after snapshot");
  compat::StoredLogRecord record;
  Check(log->Read(13, record), "read correction");
  Require(record.term == 5 && record.type == compat::EntryType::kData && record.payload == "Steve",
          "correction changed on disk");
}

void SnapshotHandoff(const char* stock, const char* shim) {
  // Keep the route and snapshot identical through the restart. Run the
  // uninterrupted transfer on a separate disk for comparison.
  std::string north, south;
  {
    StockServer source, receiver;
    north = source.Peer().to_string();
    south = receiver.Peer().to_string();
  }

  for (auto [writer, reader] : {std::pair{stock, shim}, std::pair{shim, stock}}) {
    for (bool cut : {false, true}) {
      TempDirectory root;
      const auto run = [&](const char* binary, const char* mode) {
        RunChild(binary, {"snapshot-voter", root.Path().string(), north, south, mode});
      };
      if (cut) {
        run(writer, "cut");
        CheckInterrupted(root.Path());
      }

      run(writer, "install");
      CheckInstalled(root.Path(), north, south);
      run(reader, "reopen");
      CheckInstalled(root.Path(), north, south);
    }
  }
}

void CopySnapshotFixture(const char* path, const char* uri) {
  braft::LocalSnapshotStorage destination(path);
  Require(destination.init() == 0, "open stock snapshot destination");
  auto* reader = destination.copy_from(uri);
  Require(reader && destination.close(reader) == 0, "copy served snapshot with stock braft");
}

void CopyStockSnapshot(const char* fixture, const char* stock) {
  TempDirectory root;
  StockServer server;
  braft::LocalSnapshotStorage source((root.Path() / "source").string());
  source.set_server_addr(server.Peer().addr);
  Require(source.init() == 0, "open stock snapshot source");
  auto* writer = source.create();
  Require(writer != nullptr, "create stock snapshot writer");
  const auto directory = std::filesystem::path(writer->get_path());
  std::filesystem::create_directory(directory / "nested");
  const std::string payload(256 * 1024 + 37, 'x');
  std::ofstream(directory / "nested/state", std::ios::binary) << payload;

  braft::SnapshotMeta meta;
  meta.set_last_included_index(12);
  meta.set_last_included_term(4);
  meta.add_peers(server.Peer().to_string());
  meta.add_old_peers("127.0.0.1:8501:7");
  braft::LocalFileMeta file;
  file.set_source(braft::FILE_SOURCE_LOCAL);
  file.set_user_meta("stock payload");
  file.set_checksum("payload checksum");
  Require(writer->save_meta(meta) == 0 && writer->add_file("nested/state", &file) == 0,
          "write stock snapshot metadata");
  Require(source.close(writer) == 0, "publish stock snapshot");
  auto* offered = source.open();
  Require(offered != nullptr, "open stock snapshot reader");
  const auto uri = offered->generate_uri_for_copy();
  Require(!uri.empty(), "serve stock snapshot reader");

  const auto path = root.Path() / "copy";
  const auto returned = root.Path() / "returned";
  if (stock) {
    RunChild(fixture, {"round-trip-snapshot-fixture", path.string(), uri, stock, returned.string()});
  } else {
    RunChild(fixture, {"copy-snapshot-fixture", "local://" + path.string(), uri});
  }

  Require(source.close(offered) == 0, "close stock source reader");

  braft::LocalSnapshotStorage copy((stock ? returned : path).string());
  Require(copy.init() == 0, "reopen copied snapshot with stock braft");
  auto* reader = copy.open();
  Require(reader != nullptr, "open copied snapshot reader");
  braft::SnapshotMeta copied;
  Require(reader->load_meta(&copied) == 0 && copied.SerializeAsString() == meta.SerializeAsString(),
          "preserve stock snapshot position and voters");
  braft::LocalFileMeta copied_file;
  Require(reader->get_file_meta("nested/state", &copied_file) == 0 &&
              copied_file.source() == braft::FILE_SOURCE_LOCAL && copied_file.user_meta() == file.user_meta() &&
              copied_file.checksum() == file.checksum(),
          "preserve stock file metadata");
  std::ifstream input(std::filesystem::path(reader->get_path()) / "nested/state", std::ios::binary);
  const std::string bytes{std::istreambuf_iterator<char>(input), {}};
  Require(bytes == payload, "preserve stock snapshot bytes");
  Require(copy.close(reader) == 0, "close copied snapshot reader");
}

}  // namespace stock_test
