// Can the south office save a correction while the north office has a
// full queue? Both groups use the same peer IDs and the same listener.
#include "stock_fixture.hpp"

namespace stock_test {
namespace {

std::error_code WriteName(const std::filesystem::path& directory, std::vector<compat::SnapshotFile>& files,
                          std::string_view name) {
  std::ofstream out(directory / "name");
  out << name;
  out.close();
  if (!out) {
    return std::make_error_code(std::errc::io_error);
  }

  files.push_back({"name", {}, {}, {}});
  return {};
}

// Both groups snapshot index one in term five. Only the group and the
// bytes on disk distinguish the two copies. Read the callbacks after Join.
struct File {
  std::string group;
  std::string name{};
  std::vector<std::string> events{};
  std::function<bool()> wait{};
  bool background = false;
  std::thread::id owner{};
  bool fail_save = false;
  std::vector<compat::LiveReplica::CaptureResult> captures{};

  void CheckCaptures() const {
    using Replica = compat::LiveReplica;
    using Outcome = Replica::CaptureOutcome;
    Require(captures.size() == (background ? 3 : 1), "report each manual request once");
    for (const auto& result : captures) {
      Require(result.trigger == Replica::CaptureTrigger::kManual, "keep the trigger with its writer");
    }

    if (background) {
      Require(captures[0].outcome == Outcome::kFailed && captures[0].error == std::errc::io_error && !captures[0].cut,
              "report the private write failure");
      Require(captures[1].outcome == Outcome::kFailed && captures[1].error == std::errc::operation_in_progress &&
                  !captures[1].cut,
              "report the second request while the writer is busy");
    }

    // A background writer can finish after the application reaches 2.
    // Its image still ends at the first command, Dave.
    const auto& saved = captures.back();
    Require(
        saved.outcome == Outcome::kSaved && !saved.error && saved.cut && saved.cut->term == 5 && saved.cut->index == 1,
        "report the published cut after the writer finishes");
  }

  std::unique_ptr<compat::LiveReplica> Open(const std::shared_ptr<compat::LiveRuntime>& runtime,
                                            const std::filesystem::path& root, const std::string& sender,
                                            const std::string& local) {
    compat::LiveReplica::Options options;
    options.replica = {.data_directory = root / group,
                       .group_id = group,
                       .local_peer = local,
                       .snapshot_voters = {{sender, local}, {}}};
    options.driver.election_timeout_ms = 30000;
    options.max_queued = 1;

    compat::LiveReplica::Callbacks callbacks;
    callbacks.apply = [this](uint64_t index, const auto& record) {
      owner = std::this_thread::get_id();
      name = record.payload;
      events.push_back(std::to_string(index) + " " + name);
      return std::error_code{};
    };

    if (background) {
      callbacks.freeze = [this](uint64_t index, compat::StagedSnapshot::Capture& write) {
        Require(owner == std::this_thread::get_id() && index == 1, "freeze Dave on the replica worker");
        if (std::exchange(fail_save, false)) {
          write = [](const auto& directory, auto&) {
            std::ofstream(directory / "name") << "partial";
            return std::make_error_code(std::errc::io_error);
          };
          return std::error_code{};
        }

        events.push_back("freeze " + name);

        // The replica worker can change the live name before the file opens.
        write = [owner = owner, name = name, wait = wait](const auto& directory, auto& files) {
          Require(owner != std::this_thread::get_id(), "write on the snapshot worker");
          if (!wait()) {
            return std::make_error_code(std::errc::timed_out);
          }

          return WriteName(directory, files, name);
        };
        return std::error_code{};
      };
    } else {
      callbacks.capture = [this](const auto& directory, auto& files) {
        if (wait && !wait()) {
          return std::make_error_code(std::errc::timed_out);
        }

        events.push_back("save " + name);
        return WriteName(directory, files, name);
      };
    }

    callbacks.captured = [this](const auto& result) { captures.push_back(result); };
    callbacks.load = [this](const auto& directory, const auto& manifest) {
      std::ifstream in(directory / "name");
      if (manifest.index != 1 || manifest.term != 5 || !(in >> name)) {
        return std::make_error_code(std::errc::illegal_byte_sequence);
      }

      events.push_back("load " + name);
      return std::error_code{};
    };

    std::error_code error;
    auto replica = compat::LiveReplica::Open(runtime, std::move(options), std::move(callbacks), error);
    Check(error, "open a file on the shared listener");
    return replica;
  }
};

std::future<std::error_code> Capture(compat::LiveReplica& replica) {
  auto done = std::make_shared<std::promise<std::error_code>>();
  auto result = done->get_future();
  Require(replica.SaveSnapshot([done](auto error) { done->set_value(error); }), "queue the snapshot");
  return result;
}

void Saved(std::future<std::error_code> result) {
  Require(result.wait_for(kWait) == std::future_status::ready, "wait for publication");
  Check(result.get(), "publish the snapshot");
}

void Run(bool background) {
  TempDirectory root;
  std::error_code error;
  const auto local_only = [](auto, const auto& address) { return address.remote_ip == "127.0.0.1"; };
  const std::size_t workers = background ? 1 : 2;
  auto runtime =
      compat::LiveRuntime::Start({.listen = "127.0.0.1:0", .authorize = local_only, .replica_workers = workers}, error);
  Check(error, "start one listener for both groups");
  const auto local = runtime->Address() + ":7";
  const auto sender = runtime->Address() + ":8";

  brpc::Channel channel;
  brpc::ChannelOptions client;
  client.protocol = "baidu_std";
  client.max_retry = 0;
  client.timeout_ms = 5000;
  Require(channel.Init(runtime->Address().c_str(), &client) == 0, "connect the common leader");

  // The same stock request can target either replica. Never change the
  // channel or the recipient when changing groups.
  const auto append = [&](const File& file, int64_t index, const std::string& bytes) {
    braft::AppendEntriesRequest request;
    request.set_group_id(file.group);
    request.set_server_id(sender);
    request.set_peer_id(local);
    request.set_term(5);
    request.set_prev_log_term(index == 1 ? 0 : 5);
    request.set_prev_log_index(index - 1);
    request.set_committed_index(index);
    auto* entry = request.add_entries();
    entry->set_term(5);
    entry->set_type(braft::ENTRY_TYPE_DATA);
    entry->set_data_len(bytes.size());

    compat::RpcPacket response;
    const compat::RpcPacket packet{.body = request.SerializeAsString(), .attachment = bytes};
    auto ec = compat::detail::CallRpc(channel, compat::RpcMethod::kAppendEntries, packet, response);
    if (!ec) {
      braft::AppendEntriesResponse reply;
      Require(reply.ParseFromString(response.body) && reply.success() && reply.term() == 5,
              "the addressed replica must save the entry");
    }

    return ec;
  };

  std::promise<void> entered;
  auto paused = entered.get_future();
  std::promise<void> release;
  File north{.group = "north", .background = background, .fail_save = background};
  File south{.group = "south"};
  north.wait = [&entered, gate = release.get_future().share()] {
    entered.set_value();
    return gate.wait_for(kWait) == std::future_status::ready;
  };
  auto a = north.Open(runtime, root.Path(), sender, local);
  auto b = south.Open(runtime, root.Path(), sender, local);
  Check(append(north, 1, "Dave"), "save file 1042");

  if (background) {
    auto failed = Capture(*a);
    Require(failed.wait_for(kWait) == std::future_status::ready && failed.get() == std::errc::io_error,
            "report a failed private write and let the voter retry");
    Require(std::filesystem::is_empty(root.Path() / "north" / "snapshot"), "remove the failed writer's files");
  }

  auto saving = Capture(*a);
  Require(paused.wait_for(kWait) == std::future_status::ready, "pause the north office snapshot");

  if (background) {
    auto busy = Capture(*a);
    Require(busy.wait_for(kWait) == std::future_status::ready && busy.get() == std::errc::operation_in_progress,
            "allow only one writer per replica");
    Check(append(north, 2, "Steve"), "keep applying while the snapshot writer waits");

    // Both groups share a worker. By the time the south office replies,
    // the worker has closed the north route and started draining the save.
    a->RequestStop([&] { north.events.push_back("stop"); });
  } else {
    Require(a->Post([&](auto&, auto) { north.events.push_back("drain"); }), "fill the north office queue");
    Require(append(north, 2, "refused") == std::errc::no_buffer_space, "refuse work at the full queue");
  }

  Check(append(south, 1, "Shirley"), "save file 1043 during the pause");
  Saved(Capture(*b));
  if (background) {
    Require(append(north, 3, "late") == std::errc::no_such_file_or_directory, "stop serving before the writer returns");
    Require(saving.wait_for(std::chrono::seconds(0)) == std::future_status::timeout, "wait for the save on stop");
  }

  release.set_value();
  Saved(std::move(saving));

  a.reset();
  Require(append(north, 2, "absent") == std::errc::no_such_file_or_directory, "close only the north office route");
  Check(append(south, 2, "checked"), "keep serving the south office");
  b.reset();

  // Both workers have stopped writing their observations.
  north.CheckCaptures();
  south.CheckCaptures();
  if (background) {
    Require(north.owner == south.owner, "both groups must apply on the same thread");
  }

  // Reverse the open order. The next write carries the commit index
  // that lets each voter replay the entries past its snapshot.
  north.name.clear();
  south.name.clear();
  b = south.Open(runtime, root.Path(), sender, local);
  a = north.Open(runtime, root.Path(), sender, local);
  if (background) {
    Check(append(north, 3, "filed"), "replay Alice's correction after reopening");
  } else {
    Check(append(north, 2, "Steve"), "apply Alice's correction after reopening");
  }

  Check(append(south, 3, "filed"), "apply the south office suffix after reopening");
  a.reset();
  b.reset();

  if (background) {
    Require(north.events ==
                std::vector<std::string>{"1 Dave", "freeze Dave", "2 Steve", "stop", "load Dave", "2 Steve", "3 filed"},
            "keep the frozen image and replay the later correction exactly once");
  } else {
    Require(north.events == std::vector<std::string>{"1 Dave", "save Dave", "drain", "load Dave", "2 Steve"},
            "restore the north office once and drop both refused writes");
  }

  Require(south.events == std::vector<std::string>{"1 Shirley", "save Shirley", "2 checked", "load Shirley",
                                                   "2 checked", "3 filed"},
          "restore the south office once and replay its own suffix");
}

}  // namespace

void SharedGroups() {
  Run(false);
  Run(true);
}

}  // namespace stock_test
