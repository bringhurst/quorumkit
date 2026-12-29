#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "quorumkit/abd/register.hpp"
#include "quorumkit/abd/simulation.h"

namespace quorumkit::abd {

// Who can finish Alice's interrupted write? Let Bob read the highest tag
// and copy it to a majority. The native scheduler keeps packets in flight
// across a crash. Create, use and destroy the simulation on one thread.
class Simulation final {
  // Only the group can issue a call. The type selects the result of Wait.
  template <quorumkit_abd_result Kind>
  class Call {
   public:
    [[nodiscard]] Request Id() const { return {call_.request.owner, call_.request.sequence}; }

   private:
    friend class Simulation;
    explicit Call(quorumkit_abd_sim_call call) : call_(call) {}
    quorumkit_abd_sim_call call_;
  };

 public:
  using Read = Call<QUORUMKIT_ABD_READ>;
  using Write = Call<QUORUMKIT_ABD_WRITTEN>;

  // Pass a sole writer or std::nullopt for all writers. Peers are numbered
  // from zero. Repeat the seed and calls to repeat the delivery order.
  Simulation(uint64_t peers, std::optional<Peer> writer, std::string_view initial, uint64_t seed = 42) {
    if (writer && *writer >= peers) {
      throw std::invalid_argument("The writer must belong to this register");
    }

    quorumkit_abd_simulation* group;
    const auto mode = writer.value_or(QUORUMKIT_ABD_ALL_WRITERS);
    Check(quorumkit_abd_sim_open(peers, mode, Bytes(initial), seed, &group));
    group_.reset(group);
  }

  Simulation(const Simulation&) = delete;
  Simulation& operator=(const Simulation&) = delete;

  // Each peer can have one local call in progress. Starting another call
  // after it finishes replaces the previous answer at that peer.
  [[nodiscard]] Read BeginRead(Peer reader) {
    quorumkit_abd_sim_call call;
    Check(quorumkit_abd_sim_begin_read(Handle(), reader, &call));
    return Read(call);
  }

  [[nodiscard]] Write BeginWrite(Peer writer, std::string_view value) {
    quorumkit_abd_sim_call call;
    Check(quorumkit_abd_sim_begin_write(Handle(), writer, Bytes(value), &call));
    return Write(call);
  }

  // Advance the whole group for 1 to 60,000 virtual milliseconds. An
  // empty answer leaves the request in progress. Wait again with the
  // same call. A crash invalidates the local call, even after restart.
  [[nodiscard]] std::optional<ReadResult> Wait(Read read, std::chrono::milliseconds timeout) {
    const auto answer = Advance(read, timeout);
    if (!answer) {
      return std::nullopt;
    }

    // The next native call may replace the bytes. Hand the caller a copy.
    const auto [data, size] = answer->value;
    std::string value;
    if (size) {
      value.assign(reinterpret_cast<const char*>(data), size);
    }

    return ReadResult{read.Id(), {answer->tag.counter, answer->tag.writer}, std::move(value)};
  }

  [[nodiscard]] std::optional<Tag> Wait(Write write, std::chrono::milliseconds timeout) {
    const auto answer = Advance(write, timeout);
    if (!answer) {
      return std::nullopt;
    }

    return Tag{answer->tag.counter, answer->tag.writer};
  }

  void Crash(Peer peer) { Check(quorumkit_abd_sim_crash(Handle(), peer)); }
  void Restart(Peer peer) { Check(quorumkit_abd_sim_restart(Handle(), peer)); }

 private:
  static quorumkit_abd_bytes Bytes(std::string_view value) {
    return {reinterpret_cast<const uint8_t*>(value.data()), value.size()};
  }

  static void Check(quorumkit_abd_status status) {
    switch (status) {
      case QUORUMKIT_ABD_OK:
        return;
      case QUORUMKIT_ABD_INVALID:
        throw std::invalid_argument("Check the register, peer, request, value and wait");
      case QUORUMKIT_ABD_BUSY:
        throw Busy();
      case QUORUMKIT_ABD_NOT_WRITER:
        throw NotWriter();
      default:
        throw std::runtime_error("Register simulation stopped");
    }
  }

  quorumkit_abd_simulation* Handle() const {
    if (std::this_thread::get_id() != owner_) {
      throw std::logic_error("Use the register simulation on its owner thread");
    }

    return group_.get();
  }

  template <quorumkit_abd_result Kind>
  std::optional<quorumkit_abd_sim_result> Advance(Call<Kind> call, std::chrono::milliseconds timeout) {
    quorumkit_abd_sim_result result;
    const auto status = quorumkit_abd_sim_wait(Handle(), call.call_, timeout.count(), &result);
    if (status == QUORUMKIT_ABD_INCOMPLETE) {
      return std::nullopt;
    }

    Check(status);
    if (result.kind != Kind) {
      throw std::logic_error("Register returned the wrong kind of reply");
    }

    return result;
  }

  using Group = std::unique_ptr<quorumkit_abd_simulation, decltype(&quorumkit_abd_sim_close)>;

  const std::thread::id owner_ = std::this_thread::get_id();
  Group group_{nullptr, quorumkit_abd_sim_close};
};

}  // namespace quorumkit::abd
