// Can the south office save a correction while the north office has a
// full queue? Both groups use the same peer IDs and the same listener.
#include "stock_fixture.hpp"

namespace stock_test {
namespace {

// Both groups snapshot index one in term five. Only the group and the
// bytes on disk distinguish the two copies. Read the callbacks after Join.
struct File {
  std::string group;
  std::string name{};
  std::vector<std::string> events{};
  std::function<bool()> wait{};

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
      name = record.payload;
      events.push_back(std::to_string(index) + " " + name);
      return std::error_code{};
    };
    callbacks.capture = [this](const auto& directory, auto& files) {
      if (wait && !wait()) {
        return std::make_error_code(std::errc::timed_out);
      }

      std::ofstream out(directory / "name");
      out << name;
      out.close();
      if (!out) {
        return std::make_error_code(std::errc::io_error);
      }

      files.push_back({"name", {}, {}, {}});
      events.push_back("save " + name);
      return std::error_code{};
    };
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

}  // namespace

void SharedGroups() {
  TempDirectory root;
  std::error_code error;
  const auto local_only = [](auto, const auto& address) { return address.remote_ip == "127.0.0.1"; };
  auto runtime =
      compat::LiveRuntime::Start({.listen = "127.0.0.1:0", .authorize = local_only, .replica_workers = 2}, error);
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
  File north{.group = "north"}, south{.group = "south"};
  north.wait = [&entered, gate = release.get_future().share()] {
    entered.set_value();
    return gate.wait_for(kWait) == std::future_status::ready;
  };
  auto a = north.Open(runtime, root.Path(), sender, local);
  auto b = south.Open(runtime, root.Path(), sender, local);
  Check(append(north, 1, "Dave"), "save file 1042");

  // Hold the snapshot writer and fill the last queue slot. The second
  // group must save its own entry and snapshot before we release either.
  auto saving = Capture(*a);
  Require(paused.wait_for(kWait) == std::future_status::ready, "pause the north office snapshot");
  Require(a->Post([&](auto&, auto) { north.events.push_back("drain"); }), "fill the north office queue");
  Require(append(north, 2, "refused") == std::errc::no_buffer_space, "refuse work at the full queue");
  Check(append(south, 1, "Shirley"), "save file 1043 during the pause");
  Saved(Capture(*b));
  release.set_value();
  Saved(std::move(saving));

  a.reset();
  Require(append(north, 2, "absent") == std::errc::no_such_file_or_directory, "close only the north office route");
  Check(append(south, 2, "checked"), "keep serving the south office");
  b.reset();

  // Swap the workers on reopen. The next write to the south office
  // carries the commit index that lets it replay the second entry.
  north.name.clear();
  south.name.clear();
  b = south.Open(runtime, root.Path(), sender, local);
  a = north.Open(runtime, root.Path(), sender, local);
  Check(append(north, 2, "Steve"), "apply Alice's correction after reopening");
  Check(append(south, 3, "filed"), "apply the south office suffix after reopening");
  a.reset();
  b.reset();

  Require(north.events == std::vector<std::string>{"1 Dave", "save Dave", "drain", "load Dave", "2 Steve"},
          "restore the north office once and drop both refused writes");
  Require(south.events == std::vector<std::string>{"1 Shirley", "save Shirley", "2 checked", "load Shirley",
                                                   "2 checked", "3 filed"},
          "restore the south office once and replay its own suffix");
}

}  // namespace stock_test
