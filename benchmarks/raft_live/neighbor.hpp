// Hold one voter on the front desk's runtime while another group writes.
#pragma once

#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <string_view>
#include <system_error>

#include "quorumkit/braft/live_replica.hpp"

namespace registry {

// Give the neighboring group one voter. Its work competes for the same
// replica worker without adding traffic on either follower connection.
class Neighbor final {
 public:
  Neighbor(std::string_view fault, const std::shared_ptr<quorumkit::braft::LiveRuntime>& runtime,
           const std::filesystem::path& root);
  ~Neighbor();

  void Start();
  void Release();
  void Check();

 private:
  void Pause();
  void FillQueue();
  void HideSegment();

  const std::string_view fault_;
  const std::filesystem::path root_;
  std::promise<uint64_t> elected_;
  std::promise<void> paused_;
  std::promise<void> resume_;
  bool released_ = false;

  // Only the worker writes these fields. Check them after joining it.
  bool leader_ = false;
  bool applied_ = false;
  bool saved_ = false;
  bool missing_ = false;
  std::error_code stopped_{};
  std::size_t drained_ = 0;
  std::unique_ptr<quorumkit::braft::LiveReplica> replica_;
};

}  // namespace registry
