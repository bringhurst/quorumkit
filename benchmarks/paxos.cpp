#include "quorumkit/paxos.h"

#include <benchmark/benchmark.h>

#include <stdexcept>
#include <vector>

namespace {

// What does it cost to recover one slot? Give every peer a vote. The
// ballot numbers fall as the peer numbers rise, so peer zero has the
// command we must copy. Build the replies once, then time the C call.
void PaxosSelect(benchmark::State& state) {
  const auto count = static_cast<uint64_t>(state.range(0));
  const quorumkit_paxos_configuration group{count, count, 1};
  const auto ballot = count + 1;
  std::vector<quorumkit_paxos_promise> replies;
  for (uint64_t peer = 0; peer < count; ++peer) {
    replies.push_back({peer, ballot, count - peer});
  }

  for (auto _ : state) {
    uint64_t source;
    if (!quorumkit_paxos_select(group, ballot, replies.data(), replies.size(), &source) || source != 0) {
      throw std::runtime_error("Paxos selected the wrong vote");
    }
    benchmark::DoNotOptimize(source);
  }
}
BENCHMARK(PaxosSelect)->Arg(3)->Arg(5)->Arg(64);

}  // namespace
