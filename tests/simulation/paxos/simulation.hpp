#pragma once

#include <cstdint>
#include <iosfwd>

#include "journal.hpp"

namespace quorumkit::paxos::test {

// Run the five quorum profiles with one driver and one historical vote
// oracle per group. Only the host decides how events reach each peer.
void Run(Journal& journal, uint64_t seed, std::ostream& trace);

}  // namespace quorumkit::paxos::test
