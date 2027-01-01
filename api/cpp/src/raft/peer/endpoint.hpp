#pragma once

#include <map>
#include <stdexcept>
#include <system_error>

#include "capture_lease.hpp"
#include "installations.hpp"
#include "offer_pool.hpp"
#include "snapshot_events.hpp"
#include "store.hpp"
#include "transfers.hpp"

namespace quorumkit::raft::peer {

struct Update {
  enum class Kind { kCommand = 1, kSnapshot = 2 };

  Kind kind;
  LogPosition position;
  std::string data;
};

struct Call {
  Call() = default;
  Call(uint64_t number, const RequestToken& token, std::string bytes)
      : credit(token.offer_credit), id(number), peer(token.peer), packet(std::move(bytes)), kind(token.kind) {}

  // Move the packet and credit together. Copying a packet would need
  // another reservation. Destroy the bytes before returning the slot.
  Call(Call&&) noexcept = default;
  Call& operator=(Call&& other) noexcept {
    credit.swap(other.credit);
    std::swap(id, other.id);
    peer.swap(other.peer);
    packet.swap(other.packet);
    std::swap(kind, other.kind);
    return *this;
  }

  detail::OfferCredit credit;
  uint64_t id = 0;
  std::string peer;
  std::string packet;
  RequestKind kind{};
};

// A candidate owns its bytes across an application call. Reopen has no
// download. A remote install must finish on the admitting driver's ticket.
struct Candidate {
  uint64_t ticket;
  std::optional<uint64_t> download;
  SnapshotMetadata snapshot;
  OfferPool::Credit credit;  // Drop the checked record before returning the slot.
  std::shared_ptr<const std::string> record;
  std::string_view state;  // Borrows record until the host finishes preparation.

  std::string_view State() const { return state; }
};

// The same storage error can occur on the private file or after rename.
// Only the writer can say whether the published name may have changed.
struct ImageWriteError final : std::runtime_error {
  explicit ImageWriteError(SnapshotPublication result)
      : std::runtime_error(result.error.message()), error(result.error), unchanged(!result.published) {}
  std::error_code error;
  bool unchanged;
};

// One driver, its log and its outstanding calls. The owner applies the
// updates and sends the requests after each event. Stop on an exception
// or a failed application. Restart discards calls and reopens the same log.
class Endpoint final {
 public:
  Endpoint(ReplicaConfig config, DriverOptions options, const std::string& path, bool create, std::string format,
           TimeMs now, std::optional<OfferLane> receiver = {});
  Endpoint(const Endpoint&) = delete;
  Endpoint& operator=(const Endpoint&) = delete;

  const ReplicaConfig& config() const { return config_; }
  const std::string& Format() const { return store_->Format(); }
  Driver& driver();
  // Drop the open owner while a simulation keeps the disk for restart.
  void Stop() noexcept;
  void Restart(TimeMs now);

  // Set once per open. One sender bucket covers every destination and
  // every retry. A refusal consumes no ticket or image read.
  void PaceTransfers(ByteRate rate);
  void ShareTransfers(const OfferPool& pool);
  void ShareInstalls(const OfferPool& pool);
  std::optional<Deferred> TransferWait() const noexcept { return transfer_wait_; }
  const Candidate* Pending() const { return candidate_ ? &*candidate_ : nullptr; }
  std::string Prepared(TimeMs now, uint64_t ticket);
  std::error_code SaveSnapshot(TimeMs now, std::string_view data);
  SnapshotSaves& Saves() noexcept { return saves_; }
  const SnapshotSaves& Saves() const noexcept { return saves_; }
  const Installations& Installs() const noexcept { return installs_; }
  const Transfers& Offers() const noexcept { return offers_; }

  // Drain application work before reservation. All owners sharing a
  // pool use one monotone millisecond clock. Publish on this open only.
  // Record a manual or backup minimum without starting a writer. A
  // zero minimum selects the applied index at this check. Recheck with
  // the original target to learn whether the durable cut covers it.
  [[nodiscard]] std::error_code RequestCapture(TimeMs now, uint64_t minimum, CaptureInterest& out);
  [[nodiscard]] CaptureAdmission ReserveCapture(const CapturePool& pool, TimeMs now, const CaptureRequest& request);
  [[nodiscard]] std::error_code PublishCapture(TimeMs now, CaptureLease&& lease, std::string_view data);
  // Only a private ENOSPC above this base can arm the retry clock.
  std::optional<Deferred> CaptureBackoff(uint64_t base, TimeMs now) const noexcept { return retry_.Check(base, now); }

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
  void CheckOffers();
  bool ReserveOffer(std::string_view peer, TimeMs now, detail::OfferCredit& credit);
  std::error_code MergeCapture(TimeMs now, const LogUsage& usage, uint64_t minimum, CaptureInterest& out);
  std::error_code WriteSnapshot(TimeMs now, std::string_view data, SnapshotPlan::Action trigger);

  ReplicaConfig config_;
  DriverOptions options_;
  // Destroy the driver and its log before releasing the voter lease.
  std::unique_ptr<Store> store_;
  std::vector<Update> updates_;
  std::optional<ByteBucket> transfers_;
  std::optional<OfferLane> sender_;
  std::optional<OfferLane> receiver_;
  std::optional<Deferred> transfer_wait_;
  SnapshotSaves saves_;
  Installations installs_;
  Transfers offers_;
  uint64_t capture_owner_ = 0;
  uint64_t wanted_ = 0;
  CaptureRetry retry_;
  ReplayGrace grace_;
  std::weak_ptr<const CaptureLease::Job> job_;
  std::weak_ptr<CapturePool::Permit> capture_;
  std::optional<Candidate> candidate_;
  uint64_t sequence_ = 0;
  std::map<uint64_t, RequestToken> calls_;
  std::unique_ptr<Driver> driver_;
};

}  // namespace quorumkit::raft::peer
