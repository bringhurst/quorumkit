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

 private:
  SnapshotPublication Write(std::string_view image) override {
    image_ = std::make_shared<const std::string>(image);
    return {.error = {}, .published = true};
  }

  std::shared_ptr<const std::string> Image(size_t) const override { return image_; }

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

SnapshotPublication Store::Publish(std::string_view image) {
  if (image.empty() || image.size() > kImage) {
    return {.error = std::make_error_code(std::errc::message_size)};
  }

  const auto result = Write(image);
  if (result.published) {
    // A failed parent sync leaves the name uncertain. This session
    // cannot authorize another read. Reopen to learn which file won.
    image_bytes_ = result.error ? std::nullopt : std::optional{image.size()};
  }
  return result;
}

std::optional<Generation> Store::Pin() {
  // A single writer owns the directory. Only Publish can change the
  // length. Limit the read before allocating and reject a short record
  // even when its internal length and checksum agree.
  auto record = Image(image_bytes_.value_or(kImage));
  if (image_bytes_ && (!record || record->size() != *image_bytes_)) throw InvalidPacket();
  if (!record) return std::nullopt;

  auto view = ReadImage(*record);
  if (view.group != group_ || view.format != format_) {
    throw InvalidPacket();
  }

  image_bytes_ = record->size();
  return Generation{std::move(record), std::move(view)};
}

}  // namespace quorumkit::raft::peer
