#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <random>
#include <stdexcept>
#include <utility>

namespace quorumkit::simulation {

// B's reply is in flight when A crashes. Leave it on the wire. The
// driver that receives it checks which request it belongs to. Give each
// packet its own delay from 1 to 14 ms. Break ties in send order.
template <typename Packet>
class Network {
 public:
  explicit Network(uint64_t seed) : delays_(seed) {}

  void Send(uint64_t now, Packet packet) {
    if (now > UINT64_MAX - 15) {
      throw std::overflow_error("Simulation clock exhausted");
    }

    packets_.emplace(now + 1 + delays_() % 14, std::move(packet));
  }

  uint64_t Next() const { return packets_.empty() ? UINT64_MAX : packets_.begin()->first; }

  // Look at the pending deliveries without consuming a packet or a random draw.
  template <typename Predicate>
  uint64_t Count(Predicate matches) const {
    return std::ranges::count_if(packets_, [&](const auto& item) { return matches(item.second); });
  }

  Packet Take() {
    auto first = packets_.extract(packets_.begin());
    return std::move(first.mapped());
  }

 private:
  std::mt19937_64 delays_;
  std::multimap<uint64_t, Packet> packets_;
};

}  // namespace quorumkit::simulation
