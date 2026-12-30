// Can the simulated voter use the same recovery path as a voter on disk?
// Keep the memory disk and image alive until the session ends.
#include "store.hpp"

#include "quorumkit/raft/volatile_storage.hpp"

namespace quorumkit::raft::peer {
namespace {

class MemorySession final : public Store {
 public:
  explicit MemorySession(std::string format) : Store(std::move(format)) {}

  std::unique_ptr<Storage> OpenLog(LogPosition) override { return std::make_unique<VolatileStorage>(disk_); }

  std::error_code Publish(std::string_view image) override {
    image_ = image;
    return {};
  }

  std::string Image() const override { return image_; }

 private:
  MemoryDisk disk_;
  std::string image_;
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
    return std::make_unique<MemorySession>(std::move(format));
  }
  return OpenFiles(path, create, config, std::move(format));
}

}  // namespace quorumkit::raft::peer
