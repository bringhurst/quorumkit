#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "journal.hpp"

namespace quorumkit::paxos::test {

// Can we remove the partition and still lose the same receipt? Erase
// whole ticks, including the choices made inside each call. The driver
// has to produce every packet and disk image again. This keeps a deleted
// send from leaving a phantom packet in the queue.
class Script {
 public:
  explicit Script(const Lines& lines) {
    size_t tick = 0;
    for (const auto& line : lines) {
      if (line.starts_with("tick ")) {
        tick = ++ticks_;
      } else if (line.starts_with("event ") && line.ends_with(" heal")) {
        tick = 0;
      }

      // The initial ballot and progress checks stay in the workload.
      // Keep their inputs even when the last fault disappears.
      const auto name = std::string_view(line).substr(0, line.find(' '));
      if (name == "tick" || name == "peer" || name == "action" || name == "delay" || name == "copy" || name == "loss" ||
          name == "cut" || name == "order") {
        inputs_.push_back({tick, line});
      }
    }
  }

  template <class Try>
  void Reduce(Try try_script) {
    // Start with large chunks. Finish with single ticks and try stripping
    // the contents of each command. This finds a smaller reproducer, with
    // no claim that it is the shortest possible execution.
    for (size_t width = ticks_; width != 0; width /= 2) {
      for (size_t first = 1; first <= ticks_; first += width) {
        Lines candidate;
        for (const auto& [id, line] : inputs_) {
          if (id < first || id >= first + width) {
            candidate.push_back(line);
          }
        }
        if (candidate.size() < inputs_.size() && try_script(candidate)) {
          std::erase_if(inputs_, [&](const Input& input) { return first <= input.tick && input.tick < first + width; });
        }
      }
    }

    Lines candidate;
    for (const auto& input : inputs_) {
      candidate.push_back(input.line);
    }
    for (auto& line : candidate) {
      if (line.starts_with("order ") && line.size() > 6) {
        const auto previous = std::exchange(line, "order ");
        if (!try_script(candidate)) {
          line = previous;
        }
      }
    }
  }

 private:
  struct Input {
    size_t tick;
    std::string line;
  };

  std::vector<Input> inputs_;
  size_t ticks_ = 0;
};

}  // namespace quorumkit::paxos::test
