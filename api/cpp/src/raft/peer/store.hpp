#pragma once

#include "bytes.hpp"
#include "quorumkit/raft/volatile_storage.hpp"
#include "segment_storage.hpp"

namespace quorumkit::raft::peer {

void CheckDriver(std::error_code error);

// The log owns terms, votes and entries. Each peer adds a store identity
// and one application image, published with the adapter's atomic file writer.
class Store {
 public:
  Store(const std::string& path, bool create, ReplicaConfig& config, std::string format);
  const std::string& Format() const { return format_; }

  // The caller holds the group's membership change lock across the
  // quorum read and retirement. Return false if the view is too old.
  static bool Retire(const std::string& path, const std::string& local, const MembershipView& current);

  std::unique_ptr<Storage> OpenLog(LogPosition cut);
  std::error_code Publish(std::string_view image);
  std::string Image() const;

 private:
  Store() = default;
  void Lock(const std::string& path, bool create);

  braft::FollowerOptions options_;
  std::vector<braft::detail::File> locks_;
  bool creating_ = false;
  MemoryDisk memory_;
  std::string format_;
  std::string image_;
};

}  // namespace quorumkit::raft::peer
