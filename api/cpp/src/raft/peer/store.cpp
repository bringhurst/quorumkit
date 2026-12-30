#include "store.hpp"

#include <fcntl.h>

#include <algorithm>

#include "image.hpp"
#include "profile.hpp"
#include "proto_file.hpp"
#include "quorumkit/braft/hard_state.hpp"
#include "quorumkit/braft/log_metadata.hpp"

// B restarts with A's directory. How soon can we catch the mistake?
// Check the group and peer in identity.v1 before opening the log. That
// file also records the first voters. Recovery learns about later changes
// from the snapshot and the log.

namespace quorumkit::raft::peer {
namespace {

namespace files = braft::detail;

constexpr auto kActive = "identity.v1";
constexpr auto kRetired = "retired.v1";

std::string Load(const std::filesystem::path& directory, const char* name, std::size_t limit) {
  std::optional<std::string> bytes;
  CheckDriver(files::ReadProtoFile(directory, name, limit, bytes));
  return std::move(bytes).value_or("");
}

bool Present(const std::filesystem::path& path) {
  // Treat an unexpected file or a broken symlink as occupied.
  return std::filesystem::symlink_status(path).type() != std::filesystem::file_type::not_found;
}

std::vector<std::string> Identity(const std::filesystem::path& root, const char* file, const std::string& group,
                                  const std::string& local) {
  const auto bytes = Load(root, file, kIdentity);
  Reader identity{bytes};
  if (identity.Name() != group || identity.Name() != local) {
    throw std::runtime_error("Replica identity does not match the store");
  }

  auto voters = identity.Peers();
  identity.End();
  return voters;
}

}  // namespace

void CheckDriver(std::error_code error) {
  if (error) {
    throw std::system_error(error);
  }
}

void Store::Lock(const std::string& path, bool create) {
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
}

Store::Store(const std::string& path, bool create, ReplicaConfig& config, std::string format)
    : format_(std::move(format)) {
  // Reject an unusable identity before creating the peer's directory.
  if (!ValidName(config.group_id) || !ValidName(config.local_peer) || !ValidRoster(config.initial_voters.peers) ||
      !config.initial_voters.old_peers.empty() || (!format_.empty() && !ValidName(format_))) {
    throw InvalidPacket();
  }

  if (path.empty()) {
    return;
  }

  Lock(path, create);
  const auto& root = options_.data_directory;
  if (Present(root / kRetired)) {
    throw std::runtime_error("Replica store has been retired");
  }

  if (create) {
    Writer identity;
    identity.Bytes(config.group_id);
    identity.Bytes(config.local_peer);
    identity.Peers(config.initial_voters.peers);

    CheckDriver(braft::SaveHardState(files::StoragePaths(options_).raft_meta, {}));
    CheckDriver(files::WriteProtoFile(root, kActive, identity.data));
    creating_ = true;
    return;
  }

  config.initial_voters.peers = Identity(root, kActive, config.group_id, config.local_peer);
}

bool Store::Retire(const std::string& path, const std::string& local, const MembershipView& current) {
  // The new half of a joint list can already omit B while the old half
  // still needs B's vote. Wait for a stable read after the final entry.
  if (!current.configuration_index || current.configuration_index > current.applied || current.target ||
      !current.voters.old_peers.empty() || current.voters.peers.empty() ||
      std::ranges::find(current.voters.peers, local) != current.voters.peers.end()) {
    return false;
  }

  Store store;
  store.Lock(path, false);
  const auto& root = store.options_.data_directory;
  const bool retired = Present(root / kRetired);
  if (retired && Present(root / kActive)) {
    throw std::runtime_error("Conflicting replica identities");
  }

  Identity(root, retired ? kRetired : kActive, current.group, local);
  files::File directory(open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (directory.Get() < 0) {
    throw std::system_error(files::SysError());
  }

  if (!retired) {
    // A later election or entry on this disk can expose a stale approval.
    // A disconnected peer cannot detect a change it never heard about.
    // Normal recovery would trim a torn record before checking the view.
    uint64_t term, last;
    CheckDriver(files::InspectPeer(store.options_, store.locks_, term, last));
    if (current.term < term || current.configuration_index < last) {
      return false;
    }

    // A published snapshot can lead the log after a crash during install.
    const auto image = store.Image();
    if (!image.empty()) {
      const auto saved = ReadImage(image);
      if (saved.group != current.group || current.configuration_index < saved.snapshot.position.index) {
        return false;
      }
    }

    std::filesystem::rename(root / kActive, root / kRetired);
  }

  // Repeat the sync if the previous caller lost its answer after rename.
  CheckDriver(files::SyncDirectory(directory.Get()));
  return true;
}

std::unique_ptr<Storage> Store::OpenLog(LogPosition cut) {
  if (options_.data_directory.empty()) {
    return std::make_unique<VolatileStorage>(memory_);
  }

  const auto paths = files::StoragePaths(options_);
  if (!creating_) {
    // A published image may lead the first-index marker. If the marker
    // leads the image, even repairing a torn tail would change a store
    // that has already lost part of its committed prefix.
    std::optional<int64_t> first;
    CheckDriver(braft::LoadFirstLogIndex(paths.log, first));
    if (!first || static_cast<uint64_t>(*first) > cut.index + 1) {
      throw std::runtime_error("Missing Raft snapshot for the compacted prefix");
    }

    braft::HardState vote;
    CheckDriver(braft::LoadHardState(paths.raft_meta, vote));
    if (vote.term < 0 || static_cast<uint64_t>(vote.term) < cut.term) {
      throw std::runtime_error("Snapshot term exceeds the saved Raft term");
    }
  }

  creating_ = false;
  std::error_code error;
  auto log = files::OpenStorage(paths, options_, error);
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
  return options_.data_directory.empty() ? image_ : Load(options_.data_directory, "image", kImage);
}

}  // namespace quorumkit::raft::peer
