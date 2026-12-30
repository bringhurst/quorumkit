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

// A candidate owns its bytes across an application call. Reopen has no
// download. A remote install must finish on the admitting driver's ticket.
struct Candidate {
  uint64_t ticket;
  std::optional<uint64_t> download;
  SnapshotMetadata snapshot;
  std::shared_ptr<const std::string> record;
  std::string_view state;  // Borrows record until the host finishes preparation.

  std::string_view State() const { return state; }
};

// One driver, its log and its outstanding calls. The owner applies the
// updates and sends the requests after each event. Stop on an exception
// or a failed application. Restart discards calls and reopens the same log.
class Endpoint final {
 public:
  Endpoint(ReplicaConfig config, DriverOptions options, const std::string& path, bool create, std::string format,
           TimeMs now);
  Endpoint(const Endpoint&) = delete;
  Endpoint& operator=(const Endpoint&) = delete;

  const ReplicaConfig& config() const { return config_; }
  Driver& driver();
  void Restart(TimeMs now);
  const Candidate* Pending() const { return candidate_ ? &*candidate_ : nullptr; }
  std::string Prepared(TimeMs now, uint64_t ticket);
  std::error_code SaveSnapshot(TimeMs now, std::string_view data);
  // The owner drains application work before export. No image means
  // the current published cut has yet to reach the requested index.
  std::optional<Generation> PinSnapshot(uint64_t minimum_index);
  std::vector<Update> TakeUpdates();
  std::vector<Call> TakeRequests();

  // Take the sender from the authenticated transport. An empty reply
  // means the call failed. Complete each call once, even on a timeout.
  std::string Receive(TimeMs now, std::string_view sender, std::string_view packet);
  std::error_code Complete(TimeMs now, std::string_view sender, uint64_t id, std::string_view reply);

 private:
  void Open(TimeMs now, std::optional<SnapshotMetadata> saved);

  ReplicaConfig config_;
  DriverOptions options_;
  // Destroy the driver and its log before releasing the voter lease.
  std::unique_ptr<Store> store_;
  std::vector<Update> updates_;
  std::optional<Candidate> candidate_;
  uint64_t sequence_ = 0;
  std::map<uint64_t, RequestToken> calls_;
  std::unique_ptr<Driver> driver_;
};

}  // namespace quorumkit::raft::peer
