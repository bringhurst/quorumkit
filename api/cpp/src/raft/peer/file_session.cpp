#include <fcntl.h>

#include <algorithm>

#include "image.hpp"
#include "profile.hpp"
#include "proto_file.hpp"
#include "quorumkit/braft/hard_state.hpp"
#include "quorumkit/braft/log_metadata.hpp"
#include "segment_storage.hpp"
#include "store.hpp"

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

class FileSession final : public Store {
 public:
  FileSession(const std::string& path, bool create, ReplicaConfig& config, std::string format);
  static bool Retire(const std::string& path, const std::string& local, const MembershipView& current);

  std::unique_ptr<Storage> OpenLog(LogPosition cut) override;

 private:
  FileSession() : Store({}, {}) {}
  SnapshotPublication Write(std::string_view image) override;
  std::shared_ptr<const std::string> Image(size_t limit) const override;
  void Lock(const std::string& path, bool create);

  braft::FollowerOptions options_;
  std::vector<files::File> locks_;
  bool creating_ = false;
  std::error_code reopen_;
};

void FileSession::Lock(const std::string& path, bool create) {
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

FileSession::FileSession(const std::string& path, bool create, ReplicaConfig& config, std::string format)
    : Store(config.group_id, std::move(format)) {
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
    CheckDriver(files::WriteProtoFile(root, kActive, identity.data).error);
    creating_ = true;
    return;
  }

  config.initial_voters.peers = Identity(root, kActive, config.group_id, config.local_peer);
}

bool FileSession::Retire(const std::string& path, const std::string& local, const MembershipView& current) {
  FileSession store;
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
    // Retirement has no application decoder. Check the whole record
    // and group before comparing the cut to the operator's view.
    if (const auto image = store.Image(kImage)) {
      const auto saved = ReadImage(*image);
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

std::unique_ptr<Storage> FileSession::OpenLog(LogPosition cut) {
  CheckDriver(reopen_);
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

SnapshotPublication FileSession::Write(std::string_view image) {
  if (reopen_) return {.error = reopen_, .published = true};

  const auto write = files::WriteProtoFile(options_.data_directory, "image", image);
  // The driver may keep the old cut only when the writer knows that
  // rename did not happen. A new session syncs the directory on open.
  if (write.state == files::Publication::kUncertain) reopen_ = write.error;
  return {.error = write.error, .published = write.state != files::Publication::kUnchanged};
}

std::shared_ptr<const std::string> FileSession::Image(size_t limit) const {
  CheckDriver(reopen_);

  // Read the named file once. The next publication replaces that name.
  std::optional<std::string> bytes;
  const auto error = files::ReadProtoFile(options_.data_directory, "image", limit, bytes);
  if (ImageBytes() && error == std::errc::illegal_byte_sequence) throw InvalidPacket();
  CheckDriver(error);
  return bytes ? std::make_shared<const std::string>(std::move(*bytes)) : nullptr;
}

}  // namespace

std::unique_ptr<Store> Store::OpenFiles(const std::string& path, bool create, ReplicaConfig& config,
                                        std::string format) {
  return std::make_unique<FileSession>(path, create, config, std::move(format));
}

bool Store::Retire(const std::string& path, const std::string& local, const MembershipView& current) {
  // The new half of a joint list can already omit B while the old half
  // still needs B's vote. Wait for a stable read after the final entry.
  if (!current.configuration_index || current.configuration_index > current.applied || current.target ||
      !current.voters.old_peers.empty() || current.voters.peers.empty() ||
      std::ranges::find(current.voters.peers, local) != current.voters.peers.end()) {
    return false;
  }

  return FileSession::Retire(path, local, current);
}

}  // namespace quorumkit::raft::peer
