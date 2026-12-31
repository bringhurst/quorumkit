// Can the simulated voter use the same recovery path as a voter on disk?
// Keep the memory disk and image alive until the session ends.
#include "store.hpp"

#include "quorumkit/raft/volatile_storage.hpp"

namespace quorumkit::raft::peer {
namespace {

class MemorySession final : public Store {
 public:
  MemorySession(const std::string& group, std::string format) : Store(group, std::move(format)) {}

  std::unique_ptr<Storage> OpenLog(LogPosition) override { return std::make_unique<VolatileStorage>(disk_); }

  SnapshotPublication Publish(std::string_view image) override {
    image_ = std::make_shared<const std::string>(image);
    return {.error = {}, .published = true};
  }

 private:
  std::shared_ptr<const std::string> Image() const override { return image_; }

  MemoryDisk disk_;
  std::shared_ptr<const std::string> image_;
};

}  // namespace

void CheckDriver(std::error_code error) {
  if (error) {
    throw std::system_error(error);
  }
}

std::unique_ptr<Store> Store::Open(const std::string& path, bool create, ReplicaConfig& config, std::string format) {
  // Reject an unusable identity before creating the peer's directory.
  if (!ValidName(config.group_id) || !ValidName(config.local_peer) || !ValidRoster(config.initial_voters.peers) ||
      !config.initial_voters.old_peers.empty() || (!format.empty() && !ValidName(format))) {
    throw InvalidPacket();
  }

  if (path.empty()) {
    return std::make_unique<MemorySession>(config.group_id, std::move(format));
  }
  return OpenFiles(path, create, config, std::move(format));
}

std::optional<Generation> Store::Pin() const {
  auto record = Image();
  if (!record) {
    return std::nullopt;
  }

  auto view = ReadImage(*record);
  if (view.group != group_ || view.format != format_) {
    throw InvalidPacket();
  }
  return Generation{std::move(record), std::move(view)};
}

}  // namespace quorumkit::raft::peer
