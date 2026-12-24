#pragma once

#include "bytes.hpp"
#include "segment_storage.hpp"
#include "volatile_storage.hpp"

namespace quorumkit::raft::java {

void CheckDriver(std::error_code error);

// The native log owns terms, votes and entries. Java adds a store identity
// and one application image, published with the adapter's atomic file writer.
class Store {
 public:
  Store(const std::string& path, bool create, ReplicaConfig& config);

  std::unique_ptr<Storage> OpenLog();
  std::error_code Publish(std::string_view image);
  std::string Image() const;

 private:
  braft::FollowerOptions options_;
  std::vector<braft::detail::File> locks_;
  detail::MemoryDisk memory_;
  std::string image_;
};

}  // namespace quorumkit::raft::java
