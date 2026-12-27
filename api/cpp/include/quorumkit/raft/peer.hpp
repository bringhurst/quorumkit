#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "quorumkit/raft/peer.h"
#include "quorumkit/raft/types.hpp"

namespace quorumkit::raft {

// When can B answer A? First save the entry. Apply any commands B has
// learned are committed. Then return the reply. See Raft §§5.3 and 7.
//
// Keep a Peer on its opening thread. Scope exit releases its directory.
// Call Connect once and Step in a loop to run over TLS. For a custom
// transport, take requests after opening and after each event. Tick by
// the next deadline even on a quiet link.
class Peer final {
 public:
  // Start with a fresh application on every open. Recovery can repeat
  // these calls. Keep external effects out of them. A callback must not
  // call back into this peer. Throw to stop it and withhold the reply.
  struct Options {
    std::string group;
    std::string local;
    std::filesystem::path directory;
    std::function<void(AppliedData)> apply;
    std::function<void(AppliedData)> restore = {};
  };

  struct Status {
    uint64_t term;
    uint64_t committed;
    uint64_t applied;
    uint64_t deadline_ms;
    bool leader_ready;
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

  struct Request {
    std::string destination;
    std::string data;
    Ticket ticket;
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
    return Peer(std::move(options), &voters, now_ms);
  }

  // Check the saved identity and recover the voters, snapshot and log.
  // Leave the directory for inspection if recovery fails.
  static Peer Reopen(Options options, uint64_t now_ms = Now()) { return Peer(std::move(options), nullptr, now_ms); }

  Peer(const Peer&) = delete;
  Peer& operator=(const Peer&) = delete;

  // Inspect local progress. A follower can lag behind the leader.
  [[nodiscard]] Status GetStatus() const {
    quorumkit_raft_peer_view view;
    if (quorumkit_raft_peer_inspect(Handle(), &view) != QUORUMKIT_RAFT_PEER_OK) {
      throw Stopped();
    }

    return {view.term, view.committed, view.applied, view.deadline_ms, view.leader_ready};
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
  // Match term, index and bytes in apply before issuing a receipt. A
  // proposal can still commit after the caller times out.
  [[nodiscard]] LogPosition Propose(uint64_t term, std::string_view command, uint64_t now_ms = Now()) {
    quorumkit_raft_log_position position;
    Finish(quorumkit_raft_peer_submit(Handle(), now_ms, term, Borrow(command), &position));
    return {position.term, position.index};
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
    Finish(quorumkit_raft_peer_receive(Handle(), now_ms, Name(sender), Borrow(request), &reply));
    return Copy(reply);
  }

  // Finish each call with the authenticated reply. On loss or timeout
  // pass the original destination and an empty reply.
  void Complete(Ticket ticket, const std::string& sender, std::string_view reply, uint64_t now_ms = Now()) {
    Finish(quorumkit_raft_peer_complete(Handle(), now_ms, Name(sender), ticket.value_, Borrow(reply)));
  }

  // Save up to 64 MiB of state through the last applied entry. Use the
  // same snapshot format and restore callback on every voter.
  void Snapshot(std::string_view state, uint64_t now_ms = Now()) {
    auto* peer = Handle();
    if (!restore_) {
      throw std::logic_error("Open the voter with a snapshot reader");
    }

    Finish(quorumkit_raft_peer_snapshot(peer, now_ms, Borrow(state)));
  }

 private:
  using Owner = std::unique_ptr<quorumkit_raft_peer, decltype(&quorumkit_raft_peer_close)>;

  Peer(Options options, const std::vector<std::string>* voters, uint64_t now_ms)
      : apply_(std::move(options.apply)), restore_(std::move(options.restore)) {
    const auto path = options.directory.string();
    if (!apply_ || path.empty() || path.find('\0') != std::string::npos) {
      throw std::invalid_argument("Provide a Raft directory and an apply callback");
    }

    const auto* group = Name(options.group);
    const auto* local = Name(options.local);

    quorumkit_raft_peer* raw = nullptr;
    quorumkit_raft_peer_result result;
    if (voters) {
      if (voters->empty() || voters->size() > 512) {
        throw std::invalid_argument("Choose 1 to 512 Raft voters");
      }

      std::vector<const char*> names;
      for (const auto& voter : *voters) {
        names.push_back(Name(voter));
      }

      result = quorumkit_raft_peer_create(group, local, path.c_str(), names.data(), names.size(), now_ms, &raw);
    } else {
      result = quorumkit_raft_peer_reopen(group, local, path.c_str(), now_ms, &raw);
    }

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

  static quorumkit_raft_bytes Borrow(std::string_view bytes) {
    return {reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()};
  }

  static std::string Copy(quorumkit_raft_bytes bytes) {
    return bytes.size ? std::string(reinterpret_cast<const char*>(bytes.data), bytes.size) : std::string();
  }

  quorumkit_raft_peer* Handle() const {
    if (owner_ != std::this_thread::get_id()) {
      throw std::logic_error("Use the Raft voter on its opening thread");
    }
    if (!handle_) {
      throw Stopped();
    }
    if (draining_) {
      throw std::logic_error("Finish applying the Raft entry first");
    }

    return handle_.get();
  }

  void Finish(quorumkit_raft_peer_result result) {
    if (result == QUORUMKIT_RAFT_PEER_STOPPED || result == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN) {
      handle_.reset();
      throw Stopped();
    }

    // Finish any work the driver did before refusing a call.
    Drain();
    if (result == QUORUMKIT_RAFT_PEER_NOT_LEADER) {
      throw NotLeader();
    }
    if (result != QUORUMKIT_RAFT_PEER_OK) {
      throw std::invalid_argument("Invalid Raft event, route, ticket or time");
    }
  }

  void Drain() {
    draining_ = true;
    try {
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

        Deliver(effect);
      }
    } catch (...) {
      handle_.reset();
      throw;
    }
  }

  void Deliver(const quorumkit_raft_effect& effect) {
    if (effect.kind == QUORUMKIT_RAFT_SEND) {
      requests_.push_back({effect.destination, Copy(effect.bytes), Ticket(effect.ticket)});
      return;
    }

    AppliedData entry{{effect.position.term, effect.position.index}, Copy(effect.bytes)};
    if (effect.kind == QUORUMKIT_RAFT_APPLY) {
      apply_(std::move(entry));
    } else if (effect.kind == QUORUMKIT_RAFT_RESTORE && restore_) {
      restore_(std::move(entry));
    } else {
      throw std::runtime_error("Cannot restore the Raft voter snapshot");
    }
  }

  const std::thread::id owner_ = std::this_thread::get_id();
  std::function<void(AppliedData)> apply_;
  std::function<void(AppliedData)> restore_;
  Owner handle_{nullptr, quorumkit_raft_peer_close};
  std::vector<Request> requests_;
  bool draining_ = false;
};

}  // namespace quorumkit::raft
