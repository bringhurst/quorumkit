// Reproduce the packet times in a saved Java Raft simulation.
#pragma once

#include <bit>
#include <cstdint>

namespace quorumkit::raft::simulation {

// Use the child stream from SplittableRandom(seed).split(). The parent
// takes two steps to choose the child's state and odd increment. Keep
// unsigned arithmetic throughout so negative Java seeds replay too.
// See Steele, Lea and Flood, "Fast Splittable Pseudorandom Number Generators".
class Delays {
 public:
  explicit Delays(uint64_t seed) : state_(State(seed + kStep)), step_(Increment(seed + 2 * kStep)) {}

  // Match nextInt(1, 15). Drop the incomplete block of fourteen at
  // the top of the 31-bit interval before reducing to a delay in ms.
  uint64_t Next() {
    for (;;) {
      state_ += step_;
      auto bits = (state_ ^ (state_ >> 33)) * 0x62a9d9ed799705f5ULL;
      bits = (bits ^ (bits >> 28)) * 0xcb24d0a5c88c35b3ULL;

      const auto sample = bits >> 33;
      if (sample < (1U << 31) / 14 * 14) return 1 + sample % 14;
    }
  }

 private:
  static constexpr uint64_t kStep = 0x9e3779b97f4a7c15ULL;

  static uint64_t State(uint64_t value) {
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
  }

  static uint64_t Increment(uint64_t value) {
    value = (value ^ (value >> 33)) * 0xff51afd7ed558ccdULL;
    value = (value ^ (value >> 33)) * 0xc4ceb9fe1a85ec53ULL;
    value = (value ^ (value >> 33)) | 1;

    // SplitMix changes alternating bits when the step has few bit transitions.
    return std::popcount(value ^ (value >> 1)) < 24 ? value ^ 0xaaaaaaaaaaaaaaaaULL : value;
  }

  uint64_t state_;
  const uint64_t step_;
};

}  // namespace quorumkit::raft::simulation
