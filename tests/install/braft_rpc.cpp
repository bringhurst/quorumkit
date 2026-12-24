#include <brpc/channel.h>
#include <brpc/errno.pb.h>

#include <cassert>
#include <string>
#include <system_error>

#include "quorumkit/braft/cli_client.hpp"
#include "quorumkit/braft/configuration_record.hpp"
#include "quorumkit/braft/follower_receiver.hpp"
#include "quorumkit/braft/live_replica.hpp"
#include "quorumkit/braft/peer_id.hpp"

int main() {
  std::string payload =
      "\x0a\x0d"
      "127.0.0.1:1:0"
      "\x12\x0d"
      "127.0.0.1:2:0";

  quorumkit::braft::VoterConfiguration voters;
  assert(!quorumkit::braft::DecodeConfiguration(payload, voters));
  assert(voters.peers.size() == 1 && voters.peers.front() == "127.0.0.1:1:0");
  assert(voters.old_peers.size() == 1 && voters.old_peers.front() == "127.0.0.1:2:0");

  const auto decoded = voters;
  payload.pop_back();
  assert(quorumkit::braft::DecodeConfiguration(payload, voters) == std::errc::illegal_byte_sequence);
  assert(voters.peers == decoded.peers && voters.old_peers == decoded.old_peers);

  std::error_code ec;
  auto runtime = quorumkit::braft::LiveRuntime::Start(
      {.listen = "127.0.0.1:0", .authorize = [](auto, const auto&) { return false; }}, ec);
  assert(!ec && runtime);
  const auto address = runtime->Address();
  assert(address.starts_with("127.0.0.1:"));

  const auto name = address + ":-7:0";
  const auto replica = quorumkit::braft::ParseReplicaId(name);
  assert(replica && replica->endpoint == address && replica->index == -7);
  assert(!quorumkit::braft::ParseReplicaId(address));
  assert(!quorumkit::braft::ParseReplicaId(address + ":0:1"));
  assert(!quorumkit::braft::ParseReplicaId(address + ":2147483648"));

  brpc::Channel channel;
  brpc::ChannelOptions options;
  options.protocol = "baidu_std";
  options.timeout_ms = 1000;
  options.max_retry = 0;
  assert(channel.Init(address.c_str(), &options) == 0);
  const quorumkit::braft::CliClient client(channel, "g", address + ":0");
  std::string leader;
  assert(client.GetLeader(leader).value() == brpc::ENOMETHOD && leader.empty());
}
