#pragma once

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace quorumkit::simulation {

// Which message first lets Charlie see an older name? Visit every state
// one event away before taking a second step. A parent link then gives a
// shortest path to the first bad state in this graph. Each edge costs one.
struct Result {
  size_t states = 0;
  size_t transitions = 0;
  size_t depth = 0;
  size_t terminals = 0;
  size_t cutoffs = 0;
  std::string failure;
  std::vector<std::string> path;

  void Print(const std::string& name) const {
    std::cout << name << " states=" << states << " transitions=" << transitions << " depth=" << depth
              << " terminals=" << terminals << " cutoffs=" << cutoffs;
    if (!failure.empty()) {
      std::cout << " counterexample: " << failure << '\n';
      for (const auto& event : path) {
        std::cout << "  " << event << '\n';
      }
    } else {
      std::cout << (cutoffs ? " incomplete\n" : " complete\n");
    }
  }
};

// A model lists every enabled successor and checks the observation at each
// node. Include pending messages, remaining faults and the checker's memory
// in State. The set compares whole states and keeps their addresses stable.
template <class State, class Model>
Result Explore(const State& initial, const Model& model, size_t limit) {
  struct Node {
    const State* state;
    size_t parent;
    size_t depth;
    std::string event;
  };

  std::set<State> seen;
  std::vector<Node> queue;
  Result result;
  const auto root = seen.insert(initial).first;
  queue.push_back({&*root, 0, 0, {}});

  for (size_t i = 0; i < queue.size(); ++i) {
    const auto& state = *queue[i].state;
    const auto depth = queue[i].depth;
    result.depth = depth;
    result.failure = model.Check(state);
    if (!result.failure.empty()) {
      for (size_t j = i; j != 0; j = queue[j].parent) {
        result.path.push_back(queue[j].event);
      }
      std::reverse(result.path.begin(), result.path.end());
      break;
    }

    const auto before = result.transitions;
    model.Expand(state, [&](std::string event, State next) {
      ++result.transitions;
      if (queue.size() >= limit) {
        if (!seen.contains(next)) {
          ++result.cutoffs;
        }
        return;
      }

      const auto [entry, fresh] = seen.insert(std::move(next));
      if (fresh) {
        queue.push_back({&*entry, i, depth + 1, std::move(event)});
      }
    });
    if (before == result.transitions) {
      ++result.terminals;
    }
    if (result.cutoffs != 0) {
      break;
    }
  }
  result.states = seen.size();
  return result;
}

}  // namespace quorumkit::simulation
