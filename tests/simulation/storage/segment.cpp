// Can record 42 reach C after C has reported just 41? Enumerate one
// append, one crash and one delayed ACK. Segment.lean applies the events.
#include <compare>
#include <iostream>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "explore.hpp"

namespace {

struct Schedule {
  std::set<std::string> done;
  bool queued = false;
  bool durable = false;

  // A late flush can change C's disk without changing the report in flight.
  bool reported = false;

  auto operator<=>(const Schedule&) const = default;
};

struct Model {
  bool early;

  // Defer the check until Lean has replayed the deliveries for each path.
  std::string Check(const Schedule&) const { return {}; }

  void Expand(const Schedule& state, auto deliver) const {
    auto take = [&](std::string event, Schedule next) {
      next.done.insert(event);
      deliver(std::move(event), std::move(next));
    };

    // A and B save on delivery. Only C can crash between queuing and flushing.
    for (auto [append, ack] : {std::pair{"A", "a"}, std::pair{"B", "b"}}) {
      if (!state.done.contains(append)) {
        take(append, state);
      } else if (!state.done.contains(ack)) {
        take(ack, state);
      }
    }

    if (!state.done.contains("C")) {
      auto next = state;
      next.queued = early || !state.done.contains("report");
      take("C", std::move(next));
    }

    if (state.queued) {
      auto next = state;
      next.queued = false;
      next.durable = true;
      take("flush", std::move(next));
    }

    if (state.durable && !state.done.contains("c")) {
      take("c", state);
    }

    if (!state.done.contains("old")) {
      take("old", state);
    }

    if (!state.done.contains("crash")) {
      auto next = state;
      next.queued = false;
      take("crash", std::move(next));
    }

    if (!state.done.contains("stop")) {
      take("stop", state);
    } else if (!state.done.contains("report")) {
      // A normal fence drains C's queue before it takes a picture of the disk.
      auto next = state;
      if (!early) {
        next.durable = state.durable || state.queued;
        next.queued = false;
      }

      next.reported = next.durable;
      take("report", std::move(next));
    } else if (!state.done.contains("seal")) {
      take("seal", state);
    } else if (!state.done.contains("roll")) {
      take("roll", state);
    }
  }
};

Model Rule(std::string_view name) {
  if (name != "all" && name != "two" && name != "early") {
    throw std::invalid_argument("Expected all, two or early");
  }

  // Counting two ACKs changes only the writer's commit decision. Both
  // policies have the same packets to deliver and disks to flush.
  return {name == "early"};
}

void Replay(const std::string& request) {
  std::istringstream input(request);
  std::string rule;
  input >> rule;
  const auto model = Rule(rule);

  Schedule state;
  for (std::string event; input >> event;) {
    std::optional<Schedule> after;
    model.Expand(state, [&](const std::string& choice, Schedule next) {
      if (choice == event) {
        after = std::move(next);
      }
    });

    if (!after) {
      throw std::invalid_argument("unexpected " + event + ": " + request);
    }

    state = std::move(*after);
  }
}

void Search(std::string_view rule) {
  const auto model = Rule(rule);
  auto print = [&](const std::vector<std::string>& path) {
    std::cout << rule;
    for (const auto& event : path) {
      std::cout << ' ' << event;
    }
    std::cout << '\n';
  };

  // The starting image counts as an observation before the first delivery.
  print({});

  // The largest case has 1,026 states. Stop a larger search before
  // publishing its counts as complete.
  constexpr size_t kStateLimit = 2000;
  const auto graph = quorumkit::simulation::Explore(Schedule{}, model, kStateLimit, print);
  std::cerr << rule << ": " << graph.states << " states, " << graph.transitions << " transitions, depth " << graph.depth
            << ", " << graph.terminals << " terminals, " << graph.cutoffs << " cutoffs\n";

  if (graph.cutoffs || !std::cout) {
    throw std::runtime_error("incomplete search");
  }
}

}  // namespace

int main(int argc, char** argv) try {
  if (argc != 2) {
    throw std::invalid_argument("Usage: segment_schedule all|two|early|--check");
  }

  if (std::string_view(argv[1]) == "--check") {
    for (std::string line; std::getline(std::cin, line);) {
      Replay(line);
    }

    return std::cin.eof() ? 0 : 1;
  }

  Search(argv[1]);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
