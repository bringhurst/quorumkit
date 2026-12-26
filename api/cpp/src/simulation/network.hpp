#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <random>
#include <stdexcept>
#include <utility>

namespace quorumkit::simulation {

// Two groups start with peer zero and request one. How can we tell
// their receipts apart? Give each run of a protocol a fresh number.
inline uint64_t NewGroup() {
  static std::atomic<uint64_t> last{};
  auto current = last.load();
  do {
    if (current == UINT64_MAX) {
      throw std::overflow_error("Simulation IDs exhausted");
    }
  } while (!last.compare_exchange_weak(current, current + 1));

  return current + 1;
}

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

  Packet Take() {
    auto first = packets_.extract(packets_.begin());
    return std::move(first.mapped());
  }

 private:
  std::mt19937_64 delays_;
  std::multimap<uint64_t, Packet> packets_;
};

}  // namespace quorumkit::simulation
