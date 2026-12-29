// How much does the caller pay to find the owner of a file?
#include "quorumkit/sharding.hpp"

#include <benchmark/benchmark.h>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <vector>

namespace quorumkit::sharding {
namespace {

struct Query {
  uint64_t key;
  uint64_t group;
};

// The high 16 bits visit every slot once because 40503 is odd. Check
// the answer by dividing the slot number by the number of slots per row.
std::vector<Query> Queries(uint64_t count) {
  std::vector<Query> queries;
  queries.reserve(65536);
  for (uint64_t i = 0; i < 65536; ++i) {
    const uint64_t slot = (i * 40503) % 65536;
    queries.push_back({(slot << 48) | i, 1 + slot / (65536 / count)});
  }

  return queries;
}

template <class Lookup>
void Measure(benchmark::State& state, Lookup lookup) {
  const auto queries = Queries(state.range(0));

  // Always time whole passes. Google Benchmark counts one iteration per
  // key, including the check that the caller got the right group back.
  while (state.KeepRunningBatch(queries.size())) {
    for (const auto& query : queries) {
      if (lookup(query.key) != query.group) {
        state.SkipWithError("lookup returned the wrong owner");
        return;
      }
    }
  }
}

void RingLookupC(benchmark::State& state) {
  const auto count = static_cast<uint64_t>(state.range(0));
  std::vector<quorumkit_row> rows(count);
  for (uint64_t i = 0; i < count; ++i) {
    rows[i].group = i + 1;
    rows[i].generation = 1;
    if (quorumkit_range_partition({count, false}, i, &rows[i].range) != QUORUMKIT_RING_OK) {
      throw std::runtime_error("could not partition the ring");
    }
  }

  quorumkit_ring* index;
  if (quorumkit_ring_create(rows.data(), count, true, &index) != QUORUMKIT_RING_OK) {
    throw std::runtime_error("could not build the index");
  }

  const std::unique_ptr<quorumkit_ring, decltype(&quorumkit_ring_destroy)> ring(index, quorumkit_ring_destroy);
  Measure(state, [&](uint64_t key) {
    const auto* hit = quorumkit_ring_lookup(ring.get(), key);
    return hit ? hit->group : 0;
  });
}

void RingLookupCpp(benchmark::State& state) {
  const auto count = static_cast<uint64_t>(state.range(0));
  std::vector<Row> rows;
  rows.reserve(count);
  for (uint64_t i = 0; i < count; ++i) {
    rows.push_back({Range::Partition({count}, i), i + 1, 1});
  }

  const auto ring = Ring::Complete(rows);
  Measure(state, [&](uint64_t key) { return ring.Lookup(key).value().group; });
}

BENCHMARK(RingLookupC)->Arg(16)->Arg(256)->Arg(65536)->UseRealTime();
BENCHMARK(RingLookupCpp)->Arg(16)->Arg(256)->Arg(65536)->UseRealTime();

}  // namespace
}  // namespace quorumkit::sharding
