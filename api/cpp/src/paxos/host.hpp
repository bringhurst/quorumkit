#pragma once

#include <exception>
#include <stdexcept>

#include "quorumkit/paxos/driver.hpp"

namespace quorumkit::paxos {

// Direct and Ring Paxos share the same sequence. Ask before changing
// state so a voter that spent its last ballot can still answer a peer.
inline Ballot NextBallot(Peer peer, uint64_t size, Ballot floor) {
  Ballot next;
  if (!quorumkit_paxos_next_ballot(size, peer, floor, &next)) {
    throw std::logic_error("Invalid Paxos ballot request");
  }
  if (next == 0) {
    throw BallotsExhausted();
  }

  return next;
}

template <class Storage>
struct StoreLease {
  explicit StoreLease(Storage& store) : store(store) {
    if (store.open_.test_and_set()) {
      throw std::logic_error("Paxos store already open");
    }
  }
  ~StoreLease() { store.open_.clear(); }

  StoreLease(const StoreLease&) = delete;
  StoreLease& operator=(const StoreLease&) = delete;

  Storage& store;
};

// What if the host runs out of memory while we build a reply? A
// half-built step can have votes in memory that never reached disk.
// Refuse reentry and keep the handle stopped on any such failure.
class Change {
 public:
  explicit Change(bool& running) : running_(running) { running_ = false; }
  ~Change() { running_ = std::uncaught_exceptions() == exceptions_; }

  Change(const Change&) = delete;
  Change& operator=(const Change&) = delete;

 private:
  bool& running_;
  const int exceptions_ = std::uncaught_exceptions();
};

}  // namespace quorumkit::paxos
