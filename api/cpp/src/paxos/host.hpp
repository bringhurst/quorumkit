#pragma once

#include <exception>
#include <limits>
#include <stdexcept>

#include "quorumkit/paxos/driver.hpp"

namespace quorumkit::paxos {

// A owns 1, 4, 7 in a three-peer group. If B has promised 5, which
// ballot should A try? Jump to 7 and check for exhaustion before adding.
inline Ballot NextBallot(Peer peer, uint64_t size, Ballot floor) {
  const auto offset = (peer + size - floor % size) % size + 1;
  if (offset > std::numeric_limits<Ballot>::max() - floor) {
    throw BallotsExhausted();
  }
  return floor + offset;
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
