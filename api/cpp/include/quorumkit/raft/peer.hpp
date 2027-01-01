#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "quorumkit/raft/peer.h"
#include "quorumkit/raft/policy.hpp"
#include "quorumkit/raft/snapshot.hpp"
#include "quorumkit/raft/types.hpp"

namespace quorumkit::raft {

// One process can give several fee books a common packet allowance.
// Include the native packet and the host's copy. A transport that keeps
// more copies needs credit for those too. Give each sender a turn longer
// than its heartbeat interval. Use shared_ticks on one virtual clock only.
class TransferPool final {
 public:
  using Limits = quorumkit_raft_transfer_limits;
  using Usage = quorumkit_raft_transfer_usage;

  explicit TransferPool(Limits limits) {
    quorumkit_raft_transfer_pool* pool = nullptr;
    const auto result = quorumkit_raft_transfer_pool_open(&limits, &pool);
    if (result == QUORUMKIT_RAFT_PEER_BUSY) throw std::bad_alloc();
    if (result != QUORUMKIT_RAFT_PEER_OK) throw std::invalid_argument("Invalid transfer pool limits");
    pool_.reset(pool);
  }

  // A sample can be missing during a concurrent change. Leave the
  // next check to the reporter. The peaks start at pool creation.
  [[nodiscard]] std::optional<Usage> Read() const {
    Usage usage;
    const auto result = quorumkit_raft_transfer_pool_read(pool_.get(), &usage);
    if (result == QUORUMKIT_RAFT_PEER_EMPTY) return std::nullopt;
    if (result != QUORUMKIT_RAFT_PEER_OK) throw std::logic_error("Missing transfer pool");
    return usage;
  }

 private:
  friend class Peer;
  std::unique_ptr<quorumkit_raft_transfer_pool, decltype(&quorumkit_raft_transfer_pool_close)> pool_{
      nullptr, quorumkit_raft_transfer_pool_close};
};

// When can B answer A? First save the entry. Apply any commands B has
// learned are committed. Then return the reply. See Raft §§5.3 and 7.
//
// Keep a Peer on its opening thread. Scope exit releases its directory.
// Call Connect once and Step in a loop to run over TLS. For a custom
// transport, take requests after opening and after each event. Tick by
// the next deadline even on a quiet link.
class Peer final {
 public:
  // Decode privately before publication. Only the returned function
  // can replace live state. It runs on the owner after the cut is durable.
  using Activate = std::function<void()>;
  using PrepareRestore = std::function<Activate(AppliedData)>;

  // Start with a fresh application on every open. Recovery can repeat
  // these calls. Keep external effects out of them. A callback must not
  // call back into this peer. Throw to stop it and withhold the reply.
  struct Options {
    std::string group;
    std::string local;
    std::filesystem::path directory;
    std::function<void(AppliedData)> apply;
    PrepareRestore prepare_restore = {};
    // Name the state encoding and retry rules whenever a reader is set.
    std::string snapshot_format = {};
  };

  struct ApplicationProgress {
    std::string group;
    std::optional<LogPosition> last_update;
  };

  enum class ImageStep : uint8_t {
    kIdle = QUORUMKIT_RAFT_IMAGE_IDLE,
    kCheckReopen = QUORUMKIT_RAFT_IMAGE_CHECK_REOPEN,
    kCheckInstall = QUORUMKIT_RAFT_IMAGE_CHECK_INSTALL,
    kActivateReopen = QUORUMKIT_RAFT_IMAGE_ACTIVATE_REOPEN,
    kActivateInstall = QUORUMKIT_RAFT_IMAGE_ACTIVATE_INSTALL,
    kReopenFailed = QUORUMKIT_RAFT_IMAGE_REOPEN_FAILED,
    kInstallFailed = QUORUMKIT_RAFT_IMAGE_INSTALL_FAILED,
  };

  struct LogProgress {
    std::optional<LogPosition> snapshot;
    std::optional<LogPosition> tip;
    uint64_t first_index;  // First visible suffix position, even for an empty suffix.
    uint64_t committed;
    uint64_t applied;  // Includes no-ops and commands waiting on the application.
  };

  struct Diagnostics {
    bool stopped;
    bool needs_drain;
    ImageStep image_step;
    std::optional<LogProgress> log;
    std::optional<LogPosition> image;
    std::optional<LogPosition> last_restore;
    std::optional<LogPosition> last_update;
  };

  enum class OfferOutcome : uint8_t {
    kNone = QUORUMKIT_RAFT_OFFER_NONE,
    kChecking = QUORUMKIT_RAFT_OFFER_CHECKING,
    kRefused = QUORUMKIT_RAFT_OFFER_REFUSED,
    kCovered = QUORUMKIT_RAFT_OFFER_COVERED,
    kFailed = QUORUMKIT_RAFT_OFFER_FAILED,
    kReady = QUORUMKIT_RAFT_OFFER_READY,
  };

  enum class Publication : uint8_t {
    kNotWritten = QUORUMKIT_RAFT_INSTALL_NOT_WRITTEN,
    kUnchanged = QUORUMKIT_RAFT_INSTALL_UNCHANGED,
    kUncertain = QUORUMKIT_RAFT_INSTALL_UNCERTAIN,
    kPublished = QUORUMKIT_RAFT_INSTALL_PUBLISHED,
  };

  // A covered retry changes the latest offer and leaves the earlier
  // publication and log edit alone. All counts start at zero on open.
  struct Installations {
    uint64_t offers;
    uint64_t image_bytes;
    uint64_t refused;
    uint64_t covered;
    uint64_t validated;
    uint64_t published;
    uint64_t ready;      // The driver queued activation.
    uint64_t activated;  // The host finished the install.
    uint64_t reopened;   // The host activated an image from disk.
    std::optional<LogPosition> latest;
    OfferOutcome outcome;
    Publication publication;
    InstallProgress edits;
  };

  // Count whole outbound snapshot requests and the subset that repeat
  // a cut on the same replication row. Each open starts at zero.
  struct SnapshotTransfers {
    uint64_t encoded;
    uint64_t request_bytes;
    uint64_t peak_request_bytes;
    uint64_t retries;
    uint64_t retry_bytes;
    uint64_t outstanding;
    uint64_t replies;  // Includes late and negative answers.
    uint64_t no_reply;
    uint64_t paced;
    bool saturated;
    std::optional<LogPosition> latest;
  };

  enum class SaveResult : uint8_t {
    kComplete = QUORUMKIT_RAFT_SAVE_COMPLETE,
    kNoReader = QUORUMKIT_RAFT_SAVE_NO_READER,
    kTooLarge = QUORUMKIT_RAFT_SAVE_TOO_LARGE,
    kRefused = QUORUMKIT_RAFT_SAVE_REFUSED,
    kSelectionFailed = QUORUMKIT_RAFT_SAVE_SELECTION_FAILED,
    kEncodingFailed = QUORUMKIT_RAFT_SAVE_ENCODING_FAILED,
    kUnchanged = QUORUMKIT_RAFT_SAVE_UNCHANGED,
    kUncertain = QUORUMKIT_RAFT_SAVE_UNCERTAIN,
    kPublishedIncomplete = QUORUMKIT_RAFT_SAVE_PUBLISHED_INCOMPLETE,
  };

  // One local save. The owner clock can be virtual. The three durations
  // measure elapsed host time. The image size excludes file framing.
  struct SnapshotSave {
    SaveResult result;
    SnapshotPlan::Action trigger;  // Reason at admission, including on failure.
    std::optional<LogPosition> cut;
    uint64_t owner_ms;
    uint64_t state_bytes;
    uint64_t image_bytes;
    std::chrono::nanoseconds elapsed;
    std::chrono::nanoseconds encode;
    std::chrono::nanoseconds publish;
  };

  struct SnapshotSaves {
    std::vector<SnapshotSave> records;
    uint64_t dropped;
  };

  struct Status {
    uint64_t term;
    uint64_t committed;
    uint64_t applied;
    uint64_t deadline_ms;
    bool leader_ready;                        // Applied the opening entry in this term.
    std::optional<std::string> known_leader;  // Last leader heard in this term.
    bool transferring;
  };

  // Keep the whole ticket with the local call. Another open of the same
  // voter can reuse the number. Only the issuing peer can finish the call.
  class Ticket {
   public:
    [[nodiscard]] uint64_t Number() const { return value_.number; }

   private:
    friend class Peer;
    explicit Ticket(quorumkit_raft_ticket value) : value_(value) {}
    quorumkit_raft_ticket value_;
  };

  // Keep this request alive while the transport borrows data. Copies
  // share one reservation. Include all copies in the pool limits.
  class Request {
   private:
    friend class Peer;
    using Hold = std::shared_ptr<quorumkit_raft_transfer_hold>;
    Request(Hold hold, std::string peer, std::string bytes, Ticket call)
        : hold_(std::move(hold)), destination(std::move(peer)), data(std::move(bytes)), ticket(call) {}

    // Destroy the bytes before releasing the last reference to the slot.
    Hold hold_;

   public:
    Request(const Request&) = default;
    Request(Request&&) noexcept = default;

    // Keep the old hold through replacement of its packet, including
    // assignment on a transport thread after the issuing peer closes.
    Request& operator=(Request other) noexcept {
      hold_.swap(other.hold_);
      destination.swap(other.destination);
      data.swap(other.data);
      std::swap(ticket, other.ticket);
      return *this;
    }

    std::string destination;
    std::string data;
    Ticket ticket;
  };

  class QuorumRead {
   private:
    friend class Peer;
    explicit QuorumRead(quorumkit_raft_quorum_read read) : read_(read) {}
    quorumkit_raft_quorum_read read_;
  };

  class MembershipRead {
   private:
    friend class Peer;
    explicit MembershipRead(quorumkit_raft_membership_read read) : read_(read) {}
    quorumkit_raft_membership_read read_;
  };

  class VoterChange {
   private:
    friend class Peer;
    explicit VoterChange(quorumkit_raft_voter_change change) : change_(change) {}
    quorumkit_raft_voter_change change_;
  };

  // Pair the group with the position passed to apply or restore. A new
  // history needs a new group name, even on the same machines.
  struct CommitPosition {
    std::string group;
    LogPosition position;
  };

  template <class Result>
  struct Applied {
    CommitPosition commit;
    Result result;
  };

  // Copies share one decision. A caller can keep a copy to cancel from
  // another thread while the owner saves the entry or applies it.
  class Write {
   public:
    enum class Outcome { kCancelled, kUnknown, kApplied };

    // Only kCancelled rules out a charge. For kUnknown, look up the
    // request ID. For kApplied, the owner already confirmed application.
    [[nodiscard]] Outcome Cancel() const {
      switch (quorumkit_raft_write_cancel(handle_.get())) {
        case QUORUMKIT_RAFT_PEER_CANCELLED:
          return Outcome::kCancelled;
        case QUORUMKIT_RAFT_PEER_UNKNOWN:
          return Outcome::kUnknown;
        case QUORUMKIT_RAFT_PEER_OK:
          return Outcome::kApplied;
        default:
          throw std::logic_error("Pass a live Raft write");
      }
    }

   private:
    friend class Peer;
    explicit Write(quorumkit_raft_write* write) : handle_(write, quorumkit_raft_write_close) {}
    std::shared_ptr<quorumkit_raft_write> handle_;
  };

  class Cancelled final : public std::runtime_error {
   public:
    Cancelled() : std::runtime_error("The write was cancelled before admission") {}
  };

  class Busy final : public std::runtime_error {
   public:
    Busy() : std::runtime_error("Finish the earlier Raft entries or voter change first") {}
  };

  class StaleMembership final : public std::runtime_error {
   public:
    StaleMembership() : std::runtime_error("Read the Raft membership again") {}
  };

  class OutcomeUnknown final : public std::runtime_error {
   public:
    OutcomeUnknown() : std::runtime_error("The Raft request may have committed") {}
  };

  class NotLeader final : public std::runtime_error {
   public:
    NotLeader() : std::runtime_error("Wait for a ready Raft leader") {}
  };

  class Stopped final : public std::runtime_error {
   public:
    Stopped() : std::runtime_error("Raft stopped. A proposal may have committed") {}
  };

  // Pass your own monotonic milliseconds to every call to drive a test.
  static uint64_t Now() {
    const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
  }

  // Bootstrap once with 1 to 512 distinct voters including local.
  static Peer Create(Options options, const std::vector<std::string>& voters, uint64_t now_ms = Now()) {
    return Peer(std::move(options), QUORUMKIT_RAFT_BOOTSTRAP, voters, now_ms);
  }

  // Give the learner its own directory. Start serving before promotion.
  static Peer JoinAsLearner(Options options, uint64_t now_ms = Now()) {
    return Peer(std::move(options), QUORUMKIT_RAFT_JOIN_AS_LEARNER, {}, now_ms);
  }

  // Check the saved identity and recover the voters, snapshot and log.
  // Leave the directory for inspection if recovery fails.
  static Peer Reopen(Options options, uint64_t now_ms = Now()) {
    return Peer(std::move(options), QUORUMKIT_RAFT_REOPEN, {}, now_ms);
  }

  // After removing local, close it and read the stable voter list on
  // the leader. Exclude other voter changes until retirement finishes.
  // The store keeps its log for inspection. Never reuse the peer name.
  static void Retire(const std::string& local, const std::filesystem::path& directory, const MembershipView& current) {
    const auto path = directory.string();
    if (path.empty() || path.find('\0') != std::string::npos) {
      throw std::invalid_argument("Provide a Raft directory");
    }

    const auto voters = Names(current.voters.peers);
    const auto guard = Guard(current, voters);
    const auto result = quorumkit_raft_peer_retire(Name(local), path.c_str(), &guard);
    if (result == QUORUMKIT_RAFT_PEER_STALE) {
      throw StaleMembership();
    }
    if (result == QUORUMKIT_RAFT_PEER_INVALID) {
      throw std::invalid_argument("Invalid Raft membership or peer");
    }
    if (result != QUORUMKIT_RAFT_PEER_OK) {
      throw std::runtime_error("Cannot retire Raft voter directory: " + path);
    }
  }

  Peer(const Peer&) = delete;
  Peer& operator=(const Peer&) = delete;

  // For failure reports, even after the voter stops. Only commands and
  // snapshots with a successful callback on this open count. Later entries
  // can still commit. Reopen with a fresh application before reading again.
  [[nodiscard]] ApplicationProgress Progress() const {
    CheckOwner();
    return progress_;
  }

  // Return the last complete driver view and the callbacks that finished
  // on this open. A failed save can leave the disk ahead of this view.
  [[nodiscard]] Diagnostics GetDiagnostics() const {
    CheckOwner();
    auto copy = final_;
    if (handle_ && quorumkit_raft_peer_diagnostics(handle_.get(), &copy) != QUORUMKIT_RAFT_PEER_OK) {
      throw Stopped();
    }

    std::optional<LogProgress> log;
    if (copy.has_log) {
      const auto& view = copy.log;
      log = LogProgress{Position(view.snapshot), Position(view.tip), view.first_index, view.committed, view.applied};
    }
    return {!handle_ || copy.stopped,
            copy.needs_drain,
            static_cast<ImageStep>(copy.image_step),
            log,
            Position(copy.image),
            Position(copy.last_restore),
            Position(copy.last_update)};
  }

  // Copy the sender counters without completing a call or draining an effect.
  [[nodiscard]] SnapshotTransfers GetSnapshotTransfers() const {
    CheckOwner();
    auto copy = final_transfers_;
    if (handle_ && quorumkit_raft_peer_snapshot_transfers(handle_.get(), &copy) != QUORUMKIT_RAFT_PEER_OK) {
      throw Stopped();
    }
    return {copy.encoded,         copy.request_bytes, copy.peak_request_bytes, copy.retries, copy.retry_bytes,
            copy.outstanding,     copy.replies,       copy.no_reply,           copy.paced,   copy.saturated,
            Position(copy.latest)};
  }

  // Copy the receiver's work on this open, including after a failed load.
  [[nodiscard]] Installations GetInstallations() const {
    CheckOwner();
    auto copy = final_installs_;
    if (handle_ && quorumkit_raft_peer_installations(handle_.get(), &copy) != QUORUMKIT_RAFT_PEER_OK) {
      throw Stopped();
    }

    const InstallProgress edits{{copy.cut.term, copy.cut.index},
                                copy.first_index,
                                static_cast<InstallProgress::Suffix>(copy.suffix),
                                static_cast<InstallProgress::Step>(copy.through)};
    return {copy.offers,
            copy.image_bytes,
            copy.refused,
            copy.covered,
            copy.validated,
            copy.published,
            copy.ready,
            copy.activated,
            copy.reopened,
            Position(copy.latest),
            static_cast<OfferOutcome>(copy.outcome),
            static_cast<Publication>(copy.publication),
            edits};
  }

  // Inspect local progress. A follower can lag behind the leader.
  [[nodiscard]] Status GetStatus() const {
    auto* peer = Handle();
    quorumkit_raft_peer_view view;
    const char* leader;
    bool transferring;
    if (quorumkit_raft_peer_inspect(peer, &view) != QUORUMKIT_RAFT_PEER_OK ||
        quorumkit_raft_peer_leadership(peer, &leader, &transferring) != QUORUMKIT_RAFT_PEER_OK) {
      throw Stopped();
    }

    // The native peer owns the name until the next event.
    Status result{view.term, view.committed, view.applied, view.deadline_ms, view.leader_ready, {}, transferring};
    if (leader) {
      result.known_leader = leader;
    }

    return result;
  }

  // Open the TLS listener before the first event. The roster and key
  // belong in a separate directory. Each call has its own timeout.
  void Connect(const std::filesystem::path& directory, std::chrono::milliseconds timeout) {
    const auto path = directory.string();
    if (path.empty() || path.find('\0') != std::string::npos || timeout.count() < 1 || timeout.count() > 60000) {
      throw std::invalid_argument("Provide a TLS directory and a timeout of 1 to 60000 ms");
    }

    const auto result = quorumkit_raft_peer_connect(Handle(), path.c_str(), timeout.count());
    switch (result) {
      case QUORUMKIT_RAFT_PEER_UNAVAILABLE:
        throw std::runtime_error("Build the SDK with QUORUMKIT_BUILD_TRANSPORT=ON");
      case QUORUMKIT_RAFT_PEER_CONFIG:
        throw std::runtime_error("Check the TLS roster, keys and provider");
      case QUORUMKIT_RAFT_PEER_LISTEN:
        throw std::runtime_error("Cannot bind the local Raft address");
      case QUORUMKIT_RAFT_PEER_INVALID:
        throw std::logic_error("Connect once before the first Raft event");
      default:
        Finish(result);
    }
  }

  // Run one packet or timer on the steady clock. Pass zero to poll.
  void Step(std::chrono::milliseconds wait = std::chrono::milliseconds(UINT32_MAX)) {
    if (wait.count() < 0 || wait.count() > UINT32_MAX) {
      throw std::invalid_argument("Raft wait must fit in 32 bits of milliseconds");
    }

    auto* peer = Handle();
    const auto result = quorumkit_raft_peer_wait(peer, Now(), wait.count());
    if (result != QUORUMKIT_RAFT_PEER_OK) {
      Finish(result);
      return;
    }

    Finish(quorumkit_raft_peer_step(peer, Now()));
  }

  void Tick(uint64_t now_ms = Now()) { Finish(quorumkit_raft_peer_tick(Handle(), now_ms)); }

  // Propose up to 64 MiB in the observed term. NotLeader means refusal.
  // Match term, index and bytes in apply before replying. A proposal
  // can still commit after the caller times out.
  [[nodiscard]] LogPosition Propose(uint64_t term, std::string_view command, uint64_t now_ms = Now()) {
    quorumkit_raft_log_position position;
    Finish(quorumkit_raft_peer_submit(Handle(), now_ms, term, Borrow(command), &position));
    return {position.term, position.index};
  }

  // Copy the command for the host's queue. Use one absolute deadline
  // on the same monotonic clock as Tick, including time in the queue.
  [[nodiscard]] Write QueueWrite(uint64_t term, std::string_view command, uint64_t deadline_ms) {
    quorumkit_raft_write* write;
    Finish(quorumkit_raft_peer_queue_write(Handle(), term, deadline_ms, Borrow(command), &write));
    return Write(write);
  }

  // Start once. The proposal can still commit if the caller hangs up.
  [[nodiscard]] LogPosition StartWrite(const Write& write, uint64_t now_ms = Now()) {
    quorumkit_raft_log_position position;
    Finish(quorumkit_raft_peer_start_write(Handle(), now_ms, write.handle_.get(), &position));
    return {position.term, position.index};
  }

  // Drive the peer on nullopt. Once the command applies, copy the result
  // saved at its position. Later commands may have changed the state.
  template <class Lookup>
  [[nodiscard]] auto CheckWrite(const Write& write, Lookup saved, uint64_t now_ms = Now())
      -> std::optional<Applied<std::decay_t<std::invoke_result_t<Lookup&, const LogPosition&>>>> {
    quorumkit_raft_commit_position commit;
    const auto result = quorumkit_raft_peer_check_write(Handle(), now_ms, write.handle_.get(), &commit);
    if (result == QUORUMKIT_RAFT_PEER_PENDING) {
      return std::nullopt;
    }

    Finish(result);
    const LogPosition position{commit.position.term, commit.position.index};
    return Applied{CommitPosition{commit.group, position}, std::invoke(saved, position)};
  }

  // Ask another voter to campaign. Keep driving until GetStatus names
  // the target in a later term or the caller runs out of time.
  void TransferTo(uint64_t term, const std::string& target, uint64_t now_ms = Now()) {
    Finish(quorumkit_raft_peer_transfer(Handle(), now_ms, term, Name(target)));
  }

  // Check a confirmed commit on any voter. A proposal alone can be lost.
  // Drive the peer on false. On true the local state includes this entry
  // and may include later ones. No quorum round runs here.
  [[nodiscard]] bool HasApplied(const CommitPosition& commit) const {
    const auto [term, index] = commit.position;
    const auto result = quorumkit_raft_peer_check_applied(Handle(), {Name(commit.group), {term, index}});
    if (result == QUORUMKIT_RAFT_PEER_INVALID) {
      throw std::invalid_argument("Pass a committed position from this Raft group");
    }
    if (result == QUORUMKIT_RAFT_PEER_PENDING) {
      return false;
    }
    if (result != QUORUMKIT_RAFT_PEER_OK) {
      throw Stopped();
    }

    return true;
  }

  // Start after the caller asks to read. A successful start replaces
  // the previous application read. Membership reads have their own slot.
  [[nodiscard]] QuorumRead BeginRead(uint64_t term, uint64_t now_ms = Now()) {
    quorumkit_raft_quorum_read read;
    Finish(quorumkit_raft_peer_begin_read(Handle(), now_ms, term, &read));
    return QuorumRead(read);
  }

  // On false, drive the peer and check again. True consumes the ticket.
  // Read local state before processing another event.
  [[nodiscard]] bool CheckRead(QuorumRead read) {
    const auto result = quorumkit_raft_peer_check_read(Handle(), read.read_);
    if (result == QUORUMKIT_RAFT_PEER_PENDING) {
      return false;
    }

    Finish(result);
    return true;
  }

  // Ask a quorum who can vote. A new read replaces the previous read.
  [[nodiscard]] MembershipRead ReadMembership(uint64_t term, uint64_t now_ms = Now()) {
    quorumkit_raft_membership_read read;
    Finish(quorumkit_raft_peer_read_membership(Handle(), now_ms, term, &read));
    return MembershipRead(read);
  }

  // Keep driving the peer until this returns the applied lists. Save the
  // view with the approval. The leader checks it again at admission.
  [[nodiscard]] std::optional<MembershipView> CheckMembership(MembershipRead read) {
    quorumkit_raft_membership view;
    const auto result = quorumkit_raft_peer_check_membership(Handle(), read.read_, &view);
    if (result == QUORUMKIT_RAFT_PEER_PENDING) {
      return std::nullopt;
    }

    Finish(result);
    MembershipView answer{.group = view.group,
                          .term = view.term,
                          .applied = view.applied,
                          .configuration_index = view.configuration_index,
                          .voters = {Copy(view.voters), Copy(view.old_voters)},
                          .target = std::nullopt};
    if (view.target.count) {
      answer.target = Copy(view.target);
    }

    return answer;
  }

  // Catch up the learner first. Both edits go through joint consensus
  // (Raft §6). CheckChange reports the final entry once it applies.
  [[nodiscard]] VoterChange AddVoter(const std::string& learner, const MembershipView& expected,
                                     uint64_t now_ms = Now()) {
    return Change(quorumkit_raft_peer_add_voter, learner, expected, now_ms);
  }

  [[nodiscard]] VoterChange RemoveVoter(const std::string& voter, const MembershipView& expected,
                                        uint64_t now_ms = Now()) {
    return Change(quorumkit_raft_peer_remove_voter, voter, expected, now_ms);
  }

  // Save the position before starting another change. On OutcomeUnknown
  // or a timeout, read membership on the current leader before continuing.
  [[nodiscard]] std::optional<CommitPosition> CheckChange(VoterChange change) {
    quorumkit_raft_commit_position commit;
    const auto result = quorumkit_raft_peer_check_change(Handle(), change.change_, &commit);
    if (result == QUORUMKIT_RAFT_PEER_PENDING) {
      return std::nullopt;
    }

    Finish(result);
    return CommitPosition{commit.group, {commit.position.term, commit.position.index}};
  }

  // Requests and replies own their bytes. The transport can queue them.
  [[nodiscard]] std::vector<Request> TakeRequests() {
    Handle();
    return std::exchange(requests_, {});
  }

  // Take the sender from the authenticated connection. Each packet can
  // carry up to 68 MiB. Invalid packets throw std::invalid_argument.
  [[nodiscard]] std::string Receive(const std::string& sender, std::string_view request, uint64_t now_ms = Now()) {
    quorumkit_raft_bytes reply;
    Finish(quorumkit_raft_peer_deliver(Handle(), now_ms, Name(sender), Borrow(request)));
    Finish(quorumkit_raft_peer_take_reply(Handle(), &reply));
    return Copy(reply);
  }

  // Finish each call with the authenticated reply. On loss or timeout
  // pass the original destination and an empty reply.
  void Complete(Ticket ticket, const std::string& sender, std::string_view reply, uint64_t now_ms = Now()) {
    Finish(quorumkit_raft_peer_complete(Handle(), now_ms, Name(sender), ticket.value_, Borrow(reply)));
  }

  // Attach before the first offer on this open. The voter keeps the
  // pool alive after its caller drops the original handle.
  void ShareSnapshotTransfers(const TransferPool& pool) {
    CheckPool(quorumkit_raft_peer_share_snapshot_transfers(Handle(), pool.pool_.get()));
    shared_transfers_ = true;
  }

  // Give incoming stages a separate allowance before receiving traffic.
  // Hold a slot from the first private copy through publication. A
  // covered retry and a stale offer need no slot.
  void ShareSnapshotInstalls(const TransferPool& pool) {
    CheckPool(quorumkit_raft_peer_share_snapshot_installs(Handle(), pool.pool_.get()));
  }

  // Set once on this open. One sender burst pays for whole packets
  // across all destinations and retries. Allow 68 MiB for any image.
  void PaceSnapshotTransfers(SnapshotRate rate) {
    const auto result = quorumkit_raft_peer_pace_snapshot_transfers(Handle(), rate.bytes_per_second, rate.burst_bytes);
    if (result == QUORUMKIT_RAFT_PEER_INVALID) throw std::invalid_argument("Invalid or repeated transfer rate");
    if (result == QUORUMKIT_RAFT_PEER_BUSY) throw Busy();
    if (result != QUORUMKIT_RAFT_PEER_OK) {
      Stop();
      throw Stopped();
    }
  }

  // Check the current prefix after application. A plan is local to this
  // event. Check again if the host takes another step before freezing.
  [[nodiscard]] SnapshotPlan PlanSnapshot(const SnapshotPolicy& policy, SnapshotCheck request, TimeMs now_ms = Now()) {
    auto* peer = Handle();
    if (!restore_) throw std::logic_error("Open the voter with a snapshot reader");

    const auto limits = Policy(policy);
    quorumkit_raft_snapshot_advice advice;
    const auto result =
        quorumkit_raft_peer_plan_snapshot(peer, now_ms, &limits, static_cast<uint8_t>(request), &advice);
    if (result == QUORUMKIT_RAFT_PEER_BUSY) throw Busy();
    if (result == QUORUMKIT_RAFT_PEER_INVALID) throw std::invalid_argument("Invalid snapshot policy or clock");
    if (result != QUORUMKIT_RAFT_PEER_OK) {
      Stop();
      throw Stopped();
    }

    SnapshotPlan plan;
    plan.action = static_cast<SnapshotPlan::Action>(advice.decision.action);
    if (advice.decision.deadline_ms) plan.deadline_ms = advice.decision.deadline_ms;
    auto& usage = plan.usage;
    usage.snapshot = {advice.snapshot.term, advice.snapshot.index};
    usage.applied = advice.applied;
    usage.tip = {advice.tip.term, advice.tip.index};
    usage.since_snapshot.entries = usage.applied - usage.snapshot.index;
    usage.waiting.entries = usage.tip.index - usage.applied;
    if (advice.has_bytes) {
      usage.since_snapshot.bytes = advice.applied_bytes;
      usage.waiting.bytes = advice.waiting_bytes;
    }
    if (advice.latest_change) {
      usage.changes = LogUsage::Changes{advice.latest_change, std::nullopt};
      if (advice.has_oldest) usage.changes->oldest_ms = advice.oldest_ms;
    }
    return plan;
  }

  // Read without consuming. A dropped save still updates this copy.
  [[nodiscard]] std::optional<SnapshotSave> LatestSnapshotSave() const {
    CheckOwner();
    auto last = final_save_;
    if (handle_) {
      const auto result = quorumkit_raft_peer_latest_save(handle_.get(), &last);
      if (result == QUORUMKIT_RAFT_PEER_EMPTY) return std::nullopt;
      if (result != QUORUMKIT_RAFT_PEER_OK) throw Stopped();
    }
    if (!last.result) return std::nullopt;
    return Copy(last);
  }

  // Drain the saves and loss count once, even after the owner stops.
  [[nodiscard]] SnapshotSaves TakeSnapshotSaves() {
    CheckOwner();
    SnapshotSaves saves;
    // Reserve before consuming so a failed allocation leaves the batch available.
    saves.records.reserve(QUORUMKIT_RAFT_SAVE_CAPACITY);
    quorumkit_raft_snapshot_saves batch;
    if (!handle_) {
      batch = std::exchange(final_saves_, {});
    } else if (quorumkit_raft_peer_take_saves(handle_.get(), &batch) != QUORUMKIT_RAFT_PEER_OK) {
      throw Stopped();
    }

    saves.dropped = batch.dropped;
    for (size_t i = 0; i < batch.count; ++i) saves.records.push_back(Copy(batch.records[i]));
    return saves;
  }

  // Save up to 64 MiB of state through the last applied entry. Use the
  // same snapshot format and restore callback on every voter.
  void Snapshot(std::string_view state, uint64_t now_ms = Now()) {
    auto* peer = Handle();
    if (!restore_) {
      throw std::logic_error("Open the voter with a snapshot reader");
    }

    const auto result = quorumkit_raft_peer_snapshot(peer, now_ms, Borrow(state));
    if (result == QUORUMKIT_RAFT_PEER_SNAPSHOT_TOO_LARGE) {
      throw std::length_error("Snapshot state: " + std::to_string(state.size()) + " bytes, limit " +
                              std::to_string(QUORUMKIT_RAFT_MAX_SNAPSHOT_BYTES));
    }
    Finish(result);
  }

 private:
  friend class Backup;
  friend class SnapshotPool;
  using Owner = std::unique_ptr<quorumkit_raft_peer, decltype(&quorumkit_raft_peer_close)>;

  Peer(Options options, quorumkit_raft_start start, const std::vector<std::string>& voters, uint64_t now_ms)
      : progress_{options.group, {}}, apply_(std::move(options.apply)), restore_(std::move(options.prepare_restore)) {
    const auto path = options.directory.string();
    if (!apply_ || path.empty() || path.find('\0') != std::string::npos) {
      throw std::invalid_argument("Provide a Raft directory and an apply callback");
    }

    if (static_cast<bool>(restore_) != !options.snapshot_format.empty()) {
      throw std::invalid_argument("Give the snapshot reader a matching format name");
    }

    const auto names = Names(voters);
    const quorumkit_raft_peer_options config{Name(options.group),
                                             Name(options.local),
                                             path.c_str(),
                                             start,
                                             {names.empty() ? nullptr : names.data(), names.size()},
                                             restore_ ? Name(options.snapshot_format) : nullptr};
    quorumkit_raft_peer* raw = nullptr;
    const auto result = quorumkit_raft_peer_open(&config, now_ms, &raw);

    if (result == QUORUMKIT_RAFT_PEER_INVALID) {
      throw std::invalid_argument("Invalid Raft group or voter list");
    }
    if (result != QUORUMKIT_RAFT_PEER_OK) {
      throw std::runtime_error("Cannot open Raft voter directory: " + path);
    }

    handle_.reset(raw);
    Drain();
  }

  static const char* Name(const std::string& name) {
    if (name.find('\0') != std::string::npos) {
      throw std::invalid_argument("Raft names cannot contain a zero byte");
    }

    return name.c_str();
  }

  static std::vector<const char*> Names(const std::vector<std::string>& voters) {
    if (voters.size() > 512) {
      throw std::invalid_argument("Choose up to 512 Raft voters");
    }

    std::vector<const char*> names;
    for (const auto& voter : voters) {
      names.push_back(Name(voter));
    }
    return names;
  }

  static std::vector<std::string> Copy(quorumkit_raft_peer_names names) {
    std::vector<std::string> voters;
    for (size_t i = 0; i < names.count; ++i) {
      voters.emplace_back(names.names[i]);
    }
    return voters;
  }

  // The guard borrows both the names and the caller's array of pointers.
  static quorumkit_raft_membership Guard(const MembershipView& expected, const std::vector<const char*>& voters) {
    if (expected.target || !expected.voters.old_peers.empty()) {
      throw StaleMembership();
    }

    return {Name(expected.group),
            expected.term,
            expected.applied,
            expected.configuration_index,
            {voters.data(), voters.size()},
            {},
            {}};
  }

  template <typename Edit>
  VoterChange Change(Edit edit, const std::string& name, const MembershipView& expected, uint64_t now_ms) {
    auto* peer = Handle();
    const auto voters = Names(expected.voters.peers);
    const auto guard = Guard(expected, voters);
    quorumkit_raft_voter_change change;
    Finish(edit(peer, now_ms, &guard, Name(name), &change));
    return VoterChange(change);
  }

  static quorumkit_raft_snapshot_policy Policy(const SnapshotPolicy& policy) {
    const auto limit = [](std::optional<uint64_t> value) {
      return quorumkit_raft_snapshot_threshold{value.has_value(), value.value_or(0)};
    };
    return {limit(policy.max_log_entries), limit(policy.max_log_bytes), limit(policy.max_age_ms), policy.min_gap};
  }

  static quorumkit_raft_bytes Borrow(std::string_view bytes) {
    return {reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()};
  }

  static std::string Copy(quorumkit_raft_bytes bytes) {
    return bytes.size ? std::string(reinterpret_cast<const char*>(bytes.data), bytes.size) : std::string();
  }

  void CheckOwner() const {
    if (owner_ != std::this_thread::get_id()) {
      throw std::logic_error("Use the Raft voter on its opening thread");
    }
    if (draining_) {
      throw std::logic_error("Finish applying the Raft entry first");
    }
  }

  quorumkit_raft_peer* Handle() const {
    CheckOwner();
    if (!handle_) {
      throw Stopped();
    }

    return handle_.get();
  }

  static std::optional<LogPosition> Position(quorumkit_raft_log_position value) {
    if (!value.index) return std::nullopt;
    return LogPosition{value.term, value.index};
  }

  static SnapshotSave Copy(const quorumkit_raft_snapshot_save& save) {
    using std::chrono::nanoseconds;
    return {static_cast<SaveResult>(save.result),
            static_cast<SnapshotPlan::Action>(save.trigger),
            Position(save.cut),
            save.owner_ms,
            save.state_bytes,
            save.image_bytes,
            nanoseconds(save.elapsed_ns),
            nanoseconds(save.encode_ns),
            nanoseconds(save.publish_ns)};
  }

  void CheckPool(quorumkit_raft_peer_result result) {
    if (result == QUORUMKIT_RAFT_PEER_INVALID) throw std::invalid_argument("Cannot attach transfer pool");
    if (result == QUORUMKIT_RAFT_PEER_BUSY) throw Busy();
    if (result != QUORUMKIT_RAFT_PEER_OK) {
      Stop();
      throw Stopped();
    }
  }

  void Stop() noexcept {
    // The application may already be unwinding. Copy only fixed fields
    // before releasing the lease. Never ask for the next effect here.
    quorumkit_raft_peer_diagnostics(handle_.get(), &final_);
    quorumkit_raft_peer_installations(handle_.get(), &final_installs_);
    quorumkit_raft_peer_snapshot_transfers(handle_.get(), &final_transfers_);
    quorumkit_raft_peer_latest_save(handle_.get(), &final_save_);
    quorumkit_raft_peer_take_saves(handle_.get(), &final_saves_);

    // The transport cannot collect unsent packets after a stop. Give
    // back those slots even if the caller keeps the diagnostics.
    requests_.clear();
    handle_.reset();
  }

  void Finish(quorumkit_raft_peer_result result) {
    if (result == QUORUMKIT_RAFT_PEER_STOPPED || result == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN) {
      Stop();
      throw Stopped();
    }

    // Finish any work the driver did before refusing a call.
    Drain();
    if (result == QUORUMKIT_RAFT_PEER_NOT_LEADER) {
      throw NotLeader();
    }
    if (result == QUORUMKIT_RAFT_PEER_BUSY) {
      throw Busy();
    }
    if (result == QUORUMKIT_RAFT_PEER_STALE) {
      throw StaleMembership();
    }
    if (result == QUORUMKIT_RAFT_PEER_CANCELLED) {
      throw Cancelled();
    }
    if (result == QUORUMKIT_RAFT_PEER_UNKNOWN) {
      throw OutcomeUnknown();
    }
    if (result != QUORUMKIT_RAFT_PEER_OK) {
      throw std::invalid_argument("Invalid Raft event, voter, route, ticket or time");
    }
  }

  void Drain() {
    draining_ = true;
    try {
      Activate activate;
      quorumkit_raft_effect effect;
      for (;;) {
        const auto result = quorumkit_raft_peer_next(handle_.get(), &effect);
        if (result == QUORUMKIT_RAFT_PEER_EMPTY) {
          draining_ = false;
          return;
        }
        if (result != QUORUMKIT_RAFT_PEER_OK) {
          throw Stopped();
        }

        Deliver(effect, activate);
      }
    } catch (...) {
      Stop();
      draining_ = false;
      throw;
    }
  }

  void Deliver(const quorumkit_raft_effect& effect, Activate& activate) {
    if (effect.kind == QUORUMKIT_RAFT_SEND) {
      Request::Hold hold;
      if (shared_transfers_) {
        quorumkit_raft_transfer_hold* credit = nullptr;
        const auto result = quorumkit_raft_peer_hold_transfer(handle_.get(), effect.ticket, &credit);
        if (result == QUORUMKIT_RAFT_PEER_OK) {
          hold.reset(credit, quorumkit_raft_transfer_hold_close);
        } else if (result != QUORUMKIT_RAFT_PEER_EMPTY) {
          throw Stopped();
        }
      }
      requests_.push_back(Request(std::move(hold), effect.destination, Copy(effect.bytes), Ticket(effect.ticket)));
      return;
    }

    const LogPosition position{effect.position.term, effect.position.index};
    if (effect.kind == QUORUMKIT_RAFT_PREPARE_IMAGE && restore_) {
      activate = restore_({position, Copy(effect.bytes)});
      if (!activate || quorumkit_raft_peer_prepared(handle_.get(), effect.ticket) != QUORUMKIT_RAFT_PEER_OK) {
        throw Stopped();
      }
      return;
    }

    if (effect.kind == QUORUMKIT_RAFT_APPLY) {
      apply_({position, Copy(effect.bytes)});
    } else if (effect.kind == QUORUMKIT_RAFT_RESTORE && activate) {
      auto ready = std::exchange(activate, {});
      ready();
    } else {
      throw std::runtime_error("Cannot restore the Raft voter snapshot");
    }

    // Keep the previous position if the callback throws. The native
    // handle is released before the application catches the exception.
    progress_.last_update = LogPosition{effect.position.term, effect.position.index};
  }

  const std::thread::id owner_ = std::this_thread::get_id();
  ApplicationProgress progress_;
  quorumkit_raft_diagnostics final_{};
  quorumkit_raft_installations final_installs_{};
  quorumkit_raft_snapshot_transfers final_transfers_{};
  quorumkit_raft_snapshot_save final_save_{};
  quorumkit_raft_snapshot_saves final_saves_{};
  std::function<void(AppliedData)> apply_;
  PrepareRestore restore_;
  Owner handle_{nullptr, quorumkit_raft_peer_close};
  std::vector<Request> requests_;
  bool shared_transfers_ = false;
  bool draining_ = false;
};

}  // namespace quorumkit::raft
