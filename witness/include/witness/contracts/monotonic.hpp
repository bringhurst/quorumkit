// Follow one counter over its lifetime.
#pragma once

#include <concepts>
#include <optional>

namespace witness {

template <std::integral Value>
class Monotonic {
 public:
  // Accept the first reading, repeats and increases.
  bool Observe(Value value) {
    if (previous_ && value < *previous_) {
      return false;
    }

    previous_ = value;
    return true;
  }

 private:
  std::optional<Value> previous_;
};

}  // namespace witness
