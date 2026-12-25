#include "store.hpp"

#include "proto_file.hpp"
#include "quorumkit/braft/hard_state.hpp"

// B restarts with A's directory. How soon can we catch the mistake?
// Check the group and peer in identity.v1 before opening the log. That
// file also records the first voters. Recovery learns about later changes
// from the snapshot and the log.

namespace quorumkit::raft::java {
namespace {

namespace files = braft::detail;

std::string Load(const std::filesystem::path& directory, const char* name) {
  std::optional<std::string> bytes;
  CheckDriver(files::ReadProtoFile(directory, name, std::numeric_limits<int32_t>::max(), bytes));
  return std::move(bytes).value_or("");
}

}  // namespace

void CheckDriver(std::error_code error) {
  if (error) {
    throw std::system_error(error);
  }
}

Store::Store(const std::string& path, bool create, ReplicaConfig& config) {
  if (path.empty()) {
    return;
  }

  auto& root = options_.data_directory;
  root = std::filesystem::path(path) / "quorumkit";
  const auto paths = files::StoragePaths(options_);

  if (create) {
    std::filesystem::create_directories(path);
    if (!std::filesystem::create_directory(root)) {
      throw std::runtime_error("Replica store already exists");
    }
  } else if (!std::filesystem::is_regular_file(paths.log / "log_meta") ||
             !std::filesystem::is_regular_file(paths.raft_meta / "raft_meta")) {
    throw std::runtime_error("Missing replica store");
  }

  CheckDriver(files::PrepareStorage(options_, paths, locks_));

  if (create) {
    Writer identity;
    identity.Bytes(config.group_id);
    identity.Bytes(config.local_peer);
    identity.Peers(config.initial_voters.peers);

    CheckDriver(braft::SaveHardState(paths.raft_meta, {}));
    CheckDriver(files::WriteProtoFile(root, "identity.v1", identity.data));
    return;
  }

  const auto bytes = Load(root, "identity.v1");
  Reader identity{bytes};
  if (identity.Bytes() != config.group_id || identity.Bytes() != config.local_peer) {
    throw std::runtime_error("Replica identity does not match the store");
  }

  config.initial_voters.peers = identity.Peers();
  identity.End();
}

std::unique_ptr<Storage> Store::OpenLog() {
  if (options_.data_directory.empty()) {
    return std::make_unique<detail::VolatileStorage>(memory_);
  }

  std::error_code error;
  auto log = files::OpenStorage(files::StoragePaths(options_), options_, error);
  CheckDriver(error);
  return log;
}

std::error_code Store::Publish(std::string_view image) {
  if (options_.data_directory.empty()) {
    image_ = image;
    return {};
  }

  return files::WriteProtoFile(options_.data_directory, "image", image);
}

std::string Store::Image() const {
  return options_.data_directory.empty() ? image_ : Load(options_.data_directory, "image");
}

}  // namespace quorumkit::raft::java
