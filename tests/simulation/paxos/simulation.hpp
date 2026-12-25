#pragma once

#include <cstdint>
#include <iosfwd>

#include "journal.hpp"

namespace quorumkit::paxos::test {

// Run five count policies and the grid. Give each group its own vote
// history and each peer its own driver. The host schedules every event.
void Run(Journal& journal, uint64_t seed, std::ostream& trace);

}  // namespace quorumkit::paxos::test
