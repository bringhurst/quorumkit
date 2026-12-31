#pragma once

#include <memory>
#include <utility>

#include "bytes.hpp"
#include "image.hpp"

namespace quorumkit::raft::peer {

void CheckDriver(std::error_code error);

// The state in view borrows the immutable record. Keep the two together
// so a later publication or a closed session cannot change a reader.
struct Generation {
  std::shared_ptr<const std::string> record;
  ImageView view;
};

// Which state outlives the driver? One session owns a voter across
// restarts. Close each log view before reopening it or ending the session.
class Store {
 public:
  static std::unique_ptr<Store> Open(const std::string& path, bool create, ReplicaConfig& config, std::string format);
  virtual ~Store() = default;

  // The caller holds the group's membership change lock across the
  // quorum read and retirement. Return false if the view is too old.
  static bool Retire(const std::string& path, const std::string& local, const MembershipView& current);

  const std::string& Format() const { return format_; }
  virtual std::unique_ptr<Storage> OpenLog(LogPosition cut) = 0;
  // Distinguish a failed private write from a switch that may have
  // reached disk. An uncertain switch ends this storage session.
  [[nodiscard]] virtual SnapshotPublication Publish(std::string_view image) = 0;
  std::optional<Generation> Pin() const;

 protected:
  Store(std::string group, std::string format) : group_(std::move(group)), format_(std::move(format)) {}

 private:
  static std::unique_ptr<Store> OpenFiles(const std::string& path, bool create, ReplicaConfig& config,
                                          std::string format);
  virtual std::shared_ptr<const std::string> Image() const = 0;
  std::string group_;
  std::string format_;
};

}  // namespace quorumkit::raft::peer
