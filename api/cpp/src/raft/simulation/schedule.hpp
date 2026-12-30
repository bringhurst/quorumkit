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

struct Restore {
  enum class Phase { kValidate, kActivate };
  struct Ticket {
    uint64_t group;
    size_t peer;
    uint64_t generation;
    Phase phase;
    bool operator==(const Ticket&) const = default;
  };

  Ticket ticket;
  std::shared_ptr<const Image> image;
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

struct Applied {
  size_t peer;
  LogPosition position;
  std::string command;
};

// The scheduler owns time and delivery. The driver decides when to
// campaign, commit and apply each entry (Raft, Figure 2).
class Schedule {
 public:
  Schedule(size_t count, uint64_t seed);
  void Start(size_t peer);
  void Crash(size_t peer);
  void Send(size_t peer);

  // Private host boundary. Only a drained application can freeze state.
  // A restore holds the clock until the owner finishes both callbacks.
  std::error_code Save(size_t peer, std::string state);
  const std::optional<Restore>& Pending() const { return restore_; }
  bool Finish(Restore::Ticket ticket);

  template <typename Predicate>
  bool Wait(TimeMs timeout, Predicate ready) {
    if (restore_) {
      throw std::logic_error("Finish the pending restore before advancing the clock");
    }
    if (Now() > UINT64_MAX - UINT32_MAX) {
      throw std::overflow_error("Raft simulation clock exhausted");
    }

    const auto end = Now() + timeout;
    while (!ready()) {
      if (Now() == end) {
        return false;
      }

      Advance(end);
    }

    return true;
  }

  // A simulated transport failure also occupies a queue slot. It has no packet.
  uint64_t InFlight() const {
    return network_.Count([](const Flight& flight) { return flight.request || flight.reply; });
  }

  uint64_t Group() const { return group_; }
  TimeMs Now() const { return network_.Now(); }
  std::vector<Voter> voters;
  std::deque<Applied> applied;

 private:
  struct Flight {
    size_t sender;
    RequestToken token;
    std::optional<Request> request;
    std::optional<Reply> reply;
  };

  void Open(size_t peer);
  void Advance(TimeMs end);
  void Deliver(Flight flight);
  Reply Receive(Driver& driver, const Request& request, RequestKind kind) const;

  const uint64_t group_ = NewInstance();
  std::optional<Restore> restore_;
  std::vector<std::string> names_;
  std::mt19937_64 elections_;
  quorumkit::simulation::Network<Flight> network_;
};

void Check(std::error_code error);

}  // namespace quorumkit::raft::simulation

#endif
