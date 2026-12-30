#pragma once

#include <braft/raft.pb.h>
#include <braft/storage.h>
#include <brpc/channel.h>
#include <brpc/server.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "../rpc_call.hpp"
#include "node_case.hpp"
#include "quorumkit/braft/snapshot_files.hpp"
#include "quorumkit/braft/snapshot_rpc.hpp"

namespace quorumkit::braft::test {

// File 1042 still names Dave at index 12. A snapshot carries the file
// number and name separately. Only entry 13 changes the name to Steve.
// Drive the receiver through its listener so both Node libraries see the
// same install, append and commit messages.
class SnapshotVoter final : public NodeCase {
 public:
  void Run(const std::filesystem::path& root, const ::braft::PeerId& north, const ::braft::PeerId& south,
           std::string_view mode) {
    Check(mode == "cut" || mode == "install" || mode == "reopen", "unknown snapshot scenario");
    auto options = Options(root);
    options.snapshot_uri = "local://" + (root / "snapshot").string();
    options.snapshot_interval_s = 0;
    options.election_timeout_ms = 30000;
    if (mode != "reopen") {
      options.initial_conf.add_peer(north);
      options.initial_conf.add_peer(south);
    }

    ::braft::Node node("registry", south);
    Check(node.init(options) == 0, "open snapshot receiver");

    brpc::Channel channel;
    brpc::ChannelOptions client;
    client.max_retry = 0;
    client.timeout_ms = 10000;
    Check(channel.Init(south.addr, &client) == 0, "reach snapshot receiver");

    if (mode != "reopen") {
      Check(restores_ == 0, "loaded an unfinished snapshot");
      Install(channel, north, south, mode == "cut");
    }

    // On reopen the leader sends only a heartbeat. Applying Steve then
    // requires recovering the entry from the receiver's own log.
    Commit(channel, north, south, mode != "reopen");
    Wait(applied_, "wait for the correction at index 13");
    node.shutdown(nullptr);
    node.join();

    Check(restores_ == 1 && history_ == std::vector<std::string>{"1042", "Dave", "Steve"},
          "wrong snapshot or duplicate correction");
  }

  int on_snapshot_load(::braft::SnapshotReader* reader) override {
    ::braft::SnapshotMeta meta;
    Check(reader->load_meta(&meta) == 0 && meta.last_included_index() == 12 && meta.last_included_term() == 4,
          "wrong snapshot position");

    const std::filesystem::path directory = reader->get_path();
    for (const char* name : {"number", "name"}) {
      std::ifstream file(directory / name);
      Check(file.is_open(), "missing snapshot file");
      history_.emplace_back(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }

    ++restores_;
    return 0;
  }

  void on_apply(::braft::Iterator& entries) override {
    for (; entries.valid(); entries.next()) {
      Check(entries.index() == 13 && entries.term() == 5, "replay skipped or repeated an entry");
      history_.push_back(entries.data().to_string());
      applied_.set_value();
    }
  }

 private:
  static void Install(brpc::Channel& channel, const ::braft::PeerId& north, const ::braft::PeerId& south, bool cut) {
    const SnapshotManifest manifest{.index = 12,
                                    .term = 4,
                                    .peers = {north.to_string(), south.to_string()},
                                    .old_peers = {},
                                    .files = {{.name = "number", .user_meta = {}, .source = {}, .checksum = {}},
                                              {.name = "name", .user_meta = {}, .source = {}, .checksum = {}}}};

    // Both implementations fetch one file at a time. Stop the process
    // on the first request for the other file, before returning any bytes.
    // The parent checks the first file on disk before it starts a new Node.
    std::atomic<unsigned> opened = 0;
    const auto open = [&](std::string_view name, SnapshotFiles::Payload& file) {
      const unsigned bit = name == "number" ? 1 : 2;
      const unsigned files = opened.fetch_or(bit) | bit;
      if (cut && files == 3) {
        std::_Exit(0);
      }

      const std::string_view text = name == "number" ? "1042" : "Dave";
      file.size = text.size();
      file.read = [text](auto offset, auto bytes) {
        std::ranges::copy(text.substr(offset, bytes.size()), bytes.begin());
        return std::error_code{};
      };
      return std::error_code{};
    };

    std::error_code error;
    auto reader = SnapshotFiles::Open(manifest, open, {.reader_id = 1}, error);
    Check(reader && !error, "open snapshot files");
    auto service = MakeFileRpcService([&](auto, auto request, auto reply) {
      RpcPacket response;
      const auto ec = reader->GetFile(request, response);
      reply(ec, std::move(response));
    });

    brpc::Server server;
    brpc::ServerOptions options;
    options.has_builtin_services = false;
    Check(server.AddService(service.get(), brpc::SERVER_DOESNT_OWN_SERVICE) == 0 &&
              server.Start(north.addr, &options) == 0,
          "start snapshot source");

    RpcPacket offer, reply;
    const std::string address = butil::endpoint2str(north.addr).c_str();
    Check(!EncodeInstallSnapshot({.group_id = "registry",
                                  .server_id = north.to_string(),
                                  .peer_id = south.to_string(),
                                  .term = 5,
                                  .snapshot = manifest,
                                  .uri = "remote://" + address + "/1"},
                                 offer),
          "encode snapshot offer");
    InstallSnapshotResponse result;
    Check(!detail::CallRpc(channel, RpcMethod::kInstallSnapshot, offer, reply) &&
              !DecodeInstallResponse(reply, result) && result.success && result.term == 5 && !cut,
          "install the two-file snapshot");
  }

  static void Commit(brpc::Channel& channel, const ::braft::PeerId& north, const ::braft::PeerId& south, bool append) {
    ::braft::AppendEntriesRequest request;
    request.set_group_id("registry");
    request.set_server_id(north.to_string());
    request.set_peer_id(south.to_string());
    request.set_term(5);
    request.set_prev_log_term(append ? 4 : 5);
    request.set_prev_log_index(append ? 12 : 13);
    request.set_committed_index(13);

    RpcPacket packet, reply;
    if (append) {
      packet.attachment = "Steve";
      auto* entry = request.add_entries();
      entry->set_type(::braft::ENTRY_TYPE_DATA);
      entry->set_term(5);
      entry->set_data_len(packet.attachment.size());
    }

    ::braft::AppendEntriesResponse response;
    Check(request.SerializeToString(&packet.body) &&
              !detail::CallRpc(channel, RpcMethod::kAppendEntries, packet, reply) &&
              response.ParseFromString(reply.body) && response.success() && response.term() == 5,
          "commit correction after snapshot");
  }

  std::atomic<unsigned> restores_ = 0;
  std::vector<std::string> history_;
  std::promise<void> applied_;
};

}  // namespace quorumkit::braft::test
