#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>
#include <optional>
#include <span>
#include <stdexcept>
#include <thread>
#include <vector>

#include "quorumkit/swim.h"

namespace quorumkit::swim {

// Can A finish its second probe with a late reply to its first?
// Deliver the old reply. Lean checks its probe number and keeps A waiting.
// See SWIM §§3.1 and 4. A miss gives A no authority to remove a voter.
using Node = uint64_t;
using Options = quorumkit_swim_options;

enum class Health {
  kAlive = QUORUMKIT_SWIM_ALIVE,
  kSuspect = QUORUMKIT_SWIM_SUSPECT,
  kDead = QUORUMKIT_SWIM_DEAD,
  kLeft = QUORUMKIT_SWIM_LEFT
};

struct Report {
  Node subject;
  uint64_t incarnation;
  Health state;

  bool operator==(const Report&) const = default;
};

// A snapshot on the observer's clock. Only the report travels to other nodes.
class View {
 public:
  Node observer() const { return row_.observer; }
  uint64_t observed_at() const { return row_.observed_at; }

  Report report() const {
    const auto& r = row_.report;
    return {r.subject, r.incarnation, static_cast<Health>(r.state)};
  }

 private:
  friend class Detector;
  explicit View(quorumkit_swim_view row) : row_(row) {}

  quorumkit_swim_view row_;
};

struct Packet {
  Node to;
  std::vector<uint8_t> bytes;
};

enum class TimerKind {
  kAsk = QUORUMKIT_SWIM_ASK,
  kDeadline = QUORUMKIT_SWIM_DEADLINE,
  kExpire = QUORUMKIT_SWIM_EXPIRE
};

// Keep the whole token in the timer queue. Two probes can have the same due time.
class Timer {
 public:
  TimerKind kind() const { return static_cast<TimerKind>(token_.kind); }
  Node observer() const { return token_.observer; }
  Node subject() const { return token_.subject; }
  uint64_t boot() const { return token_.boot; }
  uint64_t sequence() const { return token_.sequence; }
  uint64_t incarnation() const { return token_.incarnation; }
  uint64_t due() const { return token_.due; }

 private:
  friend class Detector;
  explicit Timer(quorumkit_swim_timer token) : token_(token) {}

  quorumkit_swim_timer token_;
};

enum class Outcome {
  kMissed = QUORUMKIT_SWIM_MISSED,
  kDirect = QUORUMKIT_SWIM_DIRECT,
  kRelayed = QUORUMKIT_SWIM_RELAYED
};

struct Result {
  Outcome outcome;
  Node observer;
  Node subject;
  uint64_t boot;
  uint64_t sequence;
  uint64_t incarnation;  // Sampled at probe start.
  uint64_t started;
  uint64_t deadline;
  uint64_t observed_at;
  std::optional<Node> via;  // The helper on a relayed reply.
};

// Each step owns its data. Send or drop each packet once. Replace the
// timer set and read the changed rows even when no probe finished.
struct Step {
  uint64_t incarnation = 0;
  std::vector<Packet> outgoing;
  std::vector<Timer> timers;
  std::vector<View> changes;
  std::optional<Result> result;
};

// Open, use and destroy each detector on one thread. Use a fresh node
// and boot number after restart. Pass times from one monotone clock.
// Invalid inputs throw std::invalid_argument and leave the step alone.
// Calls on another thread throw std::logic_error. Destroying the detector
// there calls std::terminate.
// Stop on std::overflow_error (clock or counter) or std::runtime_error.
class Detector final {
 public:
  // Start with up to 512 distinct peers from trusted discovery.
  Detector(Options options, std::span<const Report> others, uint64_t now) {
    if (others.size() > QUORUMKIT_SWIM_MAX_PEERS) {
      throw std::invalid_argument("Choose up to 512 SWIM peers");
    }

    std::vector<quorumkit_swim_report> rows;
    rows.reserve(others.size());
    for (const auto& report : others) {
      rows.push_back(Native(report));
    }

    Check(quorumkit_swim_open(&options, now, rows.data(), rows.size(), &handle_, &last_));
  }

  Detector(const Detector&) = delete;
  Detector& operator=(const Detector&) = delete;

  ~Detector() {
    if (quorumkit_swim_close(handle_) != QUORUMKIT_SWIM_OK) {
      std::terminate();  // Only the opening thread can release the Lean state.
    }
  }

  // Start one probe per period. Pick a subject and up to 16 helpers.
  // Choose distinct live or suspected nodes.
  [[nodiscard]] Step Probe(uint64_t now, Node subject, std::span<const Node> helpers = {}) {
    Check(quorumkit_swim_probe(Handle(), now, subject, helpers.data(), helpers.size(), &last_));
    return LastStep();
  }

  // Authenticate the sender on this hop and protect the whole packet.
  [[nodiscard]] Step Receive(uint64_t now, Node sender, std::span<const uint8_t> bytes) {
    Check(quorumkit_swim_receive(Handle(), now, sender, bytes.data(), bytes.size(), &last_));
    return LastStep();
  }

  // Pass the time the host ran the timer, including any delay.
  [[nodiscard]] Step Timeout(uint64_t now, const Timer& timer) {
    Check(quorumkit_swim_timeout(Handle(), now, &timer.token_, &last_));
    return LastStep();
  }

  // Pass a trusted update about a peer from the starting list.
  [[nodiscard]] Step Notice(uint64_t now, Report report) {
    const auto row = Native(report);
    Check(quorumkit_swim_notice(Handle(), now, &row, &last_));
    return LastStep();
  }

  // Read the starting rows and timers, or copy the last successful step
  // again if allocation failed after the detector handled an event.
  [[nodiscard]] Step LastStep() const {
    CheckThread();

    Step step;
    step.incarnation = last_.incarnation;
    step.outgoing.reserve(last_.packet_count);
    for (size_t i = 0; i < last_.packet_count; ++i) {
      const auto& packet = last_.packets[i];
      step.outgoing.push_back({packet.to, {packet.data, packet.data + packet.size}});
    }

    step.timers.reserve(last_.timer_count);
    for (size_t i = 0; i < last_.timer_count; ++i) {
      step.timers.push_back(Timer(last_.timers[i]));
    }

    step.changes.reserve(last_.change_count);
    for (size_t i = 0; i < last_.change_count; ++i) {
      step.changes.push_back(View(last_.changes[i]));
    }

    if (last_.result) {
      step.result = ReadResult(*last_.result);
    }

    return step;
  }

 private:
  static quorumkit_swim_report Native(Report report) {
    if (report.state < Health::kAlive || report.state > Health::kLeft) {
      throw std::invalid_argument("Unknown SWIM state");
    }

    return {report.subject, report.incarnation, static_cast<quorumkit_swim_health>(report.state)};
  }

  static Result ReadResult(const quorumkit_swim_result& r) {
    std::optional<Node> via;
    if (r.outcome == QUORUMKIT_SWIM_RELAYED) {
      via = r.via;
    }

    return {static_cast<Outcome>(r.outcome),
            r.observer,
            r.subject,
            r.boot,
            r.sequence,
            r.incarnation,
            r.started,
            r.deadline,
            r.observed_at,
            via};
  }

  static void Check(quorumkit_swim_status status) {
    if (status == QUORUMKIT_SWIM_INVALID) {
      throw std::invalid_argument("Invalid SWIM input");
    }

    if (status == QUORUMKIT_SWIM_EXHAUSTED) {
      throw std::overflow_error("SWIM clock or counter exhausted");
    }

    if (status != QUORUMKIT_SWIM_OK) {
      throw std::runtime_error("SWIM detector unavailable");
    }
  }

  void CheckThread() const {
    if (owner_ != std::this_thread::get_id()) {
      throw std::logic_error("Use the SWIM detector on its opening thread");
    }
  }

  quorumkit_swim* Handle() const {
    CheckThread();
    return handle_;
  }

  const std::thread::id owner_ = std::this_thread::get_id();
  quorumkit_swim* handle_;
  quorumkit_swim_step last_;
};

}  // namespace quorumkit::swim
