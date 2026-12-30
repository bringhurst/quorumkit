#pragma once

#include <map>

#include "store.hpp"

namespace quorumkit::raft::peer {

struct Update {
  enum class Kind { kCommand = 1, kSnapshot = 2 };

  Kind kind;
  LogPosition position;
  std::string data;
};

struct Call {
  uint64_t id;
  std::string peer;
  std::string packet;
  RequestKind kind;
};

// One driver, its log and its outstanding calls. The owner applies the
// updates and sends the requests after each event. Stop on an exception
// or a failed application. Restart discards calls and reopens the same log.
class Endpoint final {
 public:
  Endpoint(ReplicaConfig config, DriverOptions options, const std::string& path, bool create, bool snapshots,
           TimeMs now);
  Endpoint(const Endpoint&) = delete;
  Endpoint& operator=(const Endpoint&) = delete;

  const ReplicaConfig& config() const { return config_; }
  Driver& driver() { return *driver_; }
  void Restart(TimeMs now);
  std::error_code SaveSnapshot(TimeMs now, std::string_view data);
  std::vector<Update> TakeUpdates();
  std::vector<Call> TakeRequests();

  // Take the sender from the authenticated transport. An empty reply
  // means the call failed. Complete each call once, even on a timeout.
  std::string Receive(TimeMs now, std::string_view sender, std::string_view packet);
  std::error_code Complete(TimeMs now, std::string_view sender, uint64_t id, std::string_view reply);

 private:
  ReplicaConfig config_;
  DriverOptions options_;
  Store store_;
  bool snapshots_;
  std::vector<Update> updates_;
  uint64_t sequence_ = 0;
  std::map<uint64_t, RequestToken> calls_;
  std::unique_ptr<Driver> driver_;
};

}  // namespace quorumkit::raft::peer
