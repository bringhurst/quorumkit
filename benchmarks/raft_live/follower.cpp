// A second group shares the front desk. Pause its follower before the
// first sync of a higher-term append. Leave the measured disks alone.
#include <brpc/channel.h>

#include <functional>
#include <stdexcept>
#include <utility>

#include "neighbor.hpp"
#include "quorumkit/braft/hard_state.hpp"
#include "quorumkit/braft/rpc.hpp"
#include "quorumkit/braft/segment_log.hpp"

namespace registry {
namespace host = quorumkit::braft;

namespace {
constexpr int64_t kTerm = 5;

// The benchmark owns the entire temporary directory. Use the same
// metadata file and segment log as the other districts.
class SlowTerm final : public host::HardStateStorage {
 public:
  SlowTerm(std::filesystem::path path, std::function<void()> pause)
      : path_(std::move(path)), pause_(std::move(pause)) {}

  std::error_code Load(host::HardState& state) const override { return host::LoadHardState(path_, state); }

  std::error_code Save(const host::HardState& state) override {
    if (state.term != kTerm || state.voted_for || !pause_) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    auto pause = std::exchange(pause_, {});
    pause();
    return host::SaveHardState(path_, state);
  }

 private:
  const std::filesystem::path path_;
  std::function<void()> pause_;
};
}  // namespace

void Neighbor::OpenFollower(const std::shared_ptr<host::LiveRuntime>& runtime) {
  std::filesystem::create_directories(root_ / "log");
  std::filesystem::create_directory(root_ / "raft_meta");

  host::LiveReplica::Options options;
  auto& replica = options.replica;
  replica.group_id = "neighbor";
  replica.local_peer = address_ + ":7";
  replica.snapshot_voters.peers = {address_ + ":8", replica.local_peer};
  replica.storage_directories = host::StorageDirectories{.log = root_ / "log", .raft_meta = {}, .snapshot = {}};
  replica.open_hard_state = [this](auto&) {
    return std::make_unique<SlowTerm>(root_ / "raft_meta", [this] { Pause(); });
  };
  options.driver.election_timeout_ms = 30000;

  host::LiveReplica::Callbacks callbacks;
  callbacks.failed = [this](auto ec) { stopped_ = ec; };
  callbacks.apply = [this](uint64_t index, const auto& record) {
    if (applied_ || index != 1 || record.term != kTerm || record.type != host::EntryType::kData ||
        record.payload != "Shirley") {
      return std::make_error_code(std::errc::illegal_byte_sequence);
    }

    applied_ = true;
    return std::error_code{};
  };

  std::error_code error;
  replica_ = host::LiveReplica::Open(runtime, std::move(options), std::move(callbacks), error);
  if (!replica_) {
    throw std::system_error(error, "open the neighboring follower");
  }
}

void Neighbor::SendAppend() {
  // Send one committed entry through the shared listener. Keep the
  // channel alive through the reply even if another district fails.
  auto channel = std::make_shared<brpc::Channel>();
  brpc::ChannelOptions options;
  options.protocol = "baidu_std";
  options.max_retry = 0;
  options.timeout_ms = 10000;
  if (channel->Init(address_.c_str(), &options) != 0) {
    throw std::runtime_error("connect to the neighboring follower");
  }

  const host::AppendEntriesRequest request{.group_id = "neighbor",
                                           .server_id = address_ + ":8",
                                           .peer_id = address_ + ":7",
                                           .term = kTerm,
                                           .prev_log_term = 0,
                                           .prev_log_index = 0,
                                           .committed_index = 1,
                                           .entries = {{kTerm, host::EntryType::kData, "Shirley", {}, {}}}};
  host::RpcPacket packet;
  if (auto ec = host::EncodeAppendEntries(request, packet.body, packet.attachment)) {
    throw std::system_error(ec, "encode the neighboring append");
  }

  auto done = std::make_shared<std::promise<bool>>();
  acknowledged_ = done->get_future();
  host::SendRpc(*channel, host::RpcMethod::kAppendEntries, std::move(packet), [channel, done](auto ec, auto reply) {
    host::AppendEntriesResponse response;
    done->set_value(!ec && !host::DecodeAppendResponse(reply.body, response) && response.success &&
                    response.term == kTerm);
  });
}

void Neighbor::CheckAppend() {
  if (!acknowledged_.get() || !applied_) {
    throw std::runtime_error("the neighboring follower did not acknowledge and apply Shirley");
  }

  // Join closed the voter. Reopen both files to check what it saved.
  host::HardState state;
  if (host::LoadHardState(root_ / "raft_meta", state) || state.term != kTerm || state.voted_for) {
    throw std::runtime_error("the neighboring follower lost its term");
  }

  std::error_code error;
  auto log = host::SegmentLog::Open(root_ / "log", {}, error);
  host::StoredLogRecord record;
  if (!log || log->LastIndex() != 1 || log->Read(1, record) || record.term != kTerm ||
      record.type != host::EntryType::kData || record.payload != "Shirley") {
    throw std::runtime_error("the neighboring follower lost its entry");
  }
}

}  // namespace registry
