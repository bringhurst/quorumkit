#ifndef QUORUMKIT_RAFT_SIMULATION_SCHEDULE_HPP
#define QUORUMKIT_RAFT_SIMULATION_SCHEDULE_HPP

#include <deque>
#include <memory>
#include <random>
#include <stdexcept>

#include "../../instance.hpp"
#include "../../simulation/network.hpp"
#include "quorumkit/raft/driver.hpp"
#include "quorumkit/raft/volatile_storage.hpp"

namespace quorumkit::raft::simulation {

struct Image {
  SnapshotMetadata metadata;
  std::string state;
};

// Which application callback just finished? Two installs can share a
// position. Reopening a voter can even load the same image again.
struct Update {
  enum class Phase { kValidate, kActivate, kApply };
  struct Ticket {
    uint64_t group;
    size_t peer;
    uint64_t generation;
    uint64_t operation;
    Phase phase;
    bool operator==(const Ticket&) const = default;
  };

  Ticket ticket;
  LogPosition position;
  std::shared_ptr<const Image> image;
  std::string command;
};

// Can a packet outlive its sender? Leave requests and replies on the
// network across a crash. Driver::Complete checks the original token
// before letting a reply reach a restarted peer.
struct Voter {
  MemoryDisk disk;
  std::shared_ptr<const Image> published;
  std::unique_ptr<Driver> driver;
  uint64_t generation = 0;

  ReplicaView View() const;
  bool Applied(LogPosition position) const;
  bool Matches(LogPosition position, std::string_view command) const;

 private:
  const LogEntry* Command(LogPosition position) const;
};

// The scheduler owns time and delivery. The driver decides when to
// campaign, commit and apply each entry (Raft, Figure 2).
class Schedule {
 public:
  Schedule(size_t count, uint64_t seed);
  void Start(size_t peer);
  void Crash(size_t peer);
  void Send(size_t peer);

  // The host owns application state. Keep each event alive until the
  // host finishes the callback or closes the group.
  std::error_code Save(size_t peer, std::string state);
  const Update* Pending() const { return updates_.empty() ? nullptr : &updates_.front(); }
  bool Finish(Update::Ticket ticket);

  enum class Progress { kReady, kTimedOut, kNeedsHost };

  // Keep one deadline for the entire call. Resume any other events tied
  // at this tick before testing the condition, even at the deadline.
  template <typename Predicate>
  Progress Until(TimeMs deadline, Predicate ready) {
    while (!Pending()) {
      if (!dispatching_) {
        if (ready()) {
          return Progress::kReady;
        }
        if (Now() >= deadline) {
          return Progress::kTimedOut;
        }
      }

      Advance(deadline);
    }
    return Progress::kNeedsHost;
  }

  TimeMs Deadline(TimeMs timeout) const {
    if (Now() > UINT64_MAX - UINT32_MAX || timeout > UINT32_MAX) {
      throw std::overflow_error("Raft simulation clock exhausted");
    }
    return Now() + timeout;
  }

  // A simulated transport failure also occupies a queue slot. It has no packet.
  uint64_t InFlight() const {
    return network_.Count([](const Flight& flight) { return flight.request || flight.reply; });
  }

  uint64_t Group() const { return group_; }
  TimeMs Now() const { return network_.Now(); }
  std::vector<Voter> voters;

 private:
  struct Flight {
    size_t sender;
    RequestToken token;
    std::optional<Request> request;
    std::optional<Reply> reply;
    std::shared_ptr<const Image> image{};
  };

  Update::Ticket Ticket(size_t peer, Update::Phase phase) const;
  void Open(size_t peer);
  void Validate(size_t peer, std::shared_ptr<const Image> image);
  void ReceiveImage(size_t target, Flight flight);
  void Publish(size_t peer);
  void Return(Flight flight);
  void Advance(TimeMs end);
  void Deliver(Flight flight);
  Reply Receive(Driver& driver, const Request& request, RequestKind kind) const;

  const uint64_t group_ = NewInstance();
  std::deque<Update> updates_;
  std::optional<uint64_t> download_;
  std::optional<Flight> response_;
  bool dispatching_ = false;
  size_t next_timer_ = 0;
  std::vector<std::string> names_;
  std::mt19937_64 elections_;
  quorumkit::simulation::Network<Flight> network_;
};

void Check(std::error_code error);

}  // namespace quorumkit::raft::simulation

#endif
