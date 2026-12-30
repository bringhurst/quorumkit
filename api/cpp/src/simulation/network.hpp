#pragma once

#include <cstdint>
#include <random>
#include <stdexcept>
#include <utility>

#include "clock.hpp"

namespace quorumkit::simulation {

// B's reply is in flight when A crashes. Leave it on the wire. The
// driver that receives it checks which request it belongs to. Use the
// original single-group delay stream to replay saved seeds.
template <typename Packet>
class Network : public Clock<Packet> {
 public:
  explicit Network(uint64_t seed) : delays_(seed) {}

  void Send(Packet packet) {
    if (this->Now() > UINT64_MAX - 15) {
      throw std::overflow_error("Simulation clock exhausted");
    }

    this->Schedule(this->Now() + 1 + delays_() % 14, std::move(packet));
  }

 private:
  std::mt19937_64 delays_;
};

}  // namespace quorumkit::simulation
