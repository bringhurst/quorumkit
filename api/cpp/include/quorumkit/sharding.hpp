// Find the unique group for a key in an immutable map or a partial cache.
#ifndef QUORUMKIT_SHARDING_HPP_
#define QUORUMKIT_SHARDING_HPP_

#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "quorumkit/sharding.h"

namespace quorumkit::sharding {

// Use Count::Full() for the one width that needs a 65th bit.
struct Count {
  uint64_t low;
  bool full = false;

  static constexpr Count Full() { return {0, true}; }
  bool operator==(const Count&) const = default;
};

// [start, stop) runs clockwise. Equal ends cover every key.
struct Range {
  uint64_t start;
  uint64_t stop;

  bool operator==(const Range&) const = default;
  bool Contains(uint64_t key) const { return quorumkit_range_contains(Native(), key); }
  bool Overlaps(Range other) const { return quorumkit_range_overlaps(Native(), other.Native()); }
  bool Within(Range outer) const { return quorumkit_range_within(Native(), outer.Native()); }

  Count Width() const {
    const auto count = quorumkit_range_width(Native());
    return {count.low, count.full};
  }

  // Give the cut to the second child. Both children must have keys.
  std::optional<std::pair<Range, Range>> Split(uint64_t cut) const {
    quorumkit_range children[2];
    if (!quorumkit_range_split(Native(), cut, children)) {
      return std::nullopt;
    }

    return std::pair{From(children[0]), From(children[1])};
  }

  // Join only disjoint neighbors in clockwise order.
  std::optional<Range> Join(Range next) const {
    quorumkit_range joined;
    if (!quorumkit_range_join(Native(), next.Native(), &joined)) {
      return std::nullopt;
    }

    return From(joined);
  }

  // Pick one row without materializing the partition. The first rows get
  // the extra keys. Index starts at zero and must be smaller than count.
  static Range Partition(Count count, uint64_t index) {
    quorumkit_range row;
    switch (quorumkit_range_partition({count.low, count.full}, index, &row)) {
      case QUORUMKIT_RING_OK:
        return From(row);
      case QUORUMKIT_RING_INVALID:
        throw std::invalid_argument("Invalid partition count or index");
      default:
        throw std::runtime_error("Could not start the Lean runtime");
    }
  }

 private:
  friend class Ring;

  quorumkit_range Native() const { return {start, stop}; }
  static Range From(quorumkit_range r) { return {r.start, r.stop}; }
};

struct Row {
  Range range;
  uint64_t group;
  uint64_t generation;

  bool operator==(const Row&) const = default;
};

// Both constructors copy the rows and throw std::invalid_argument on
// overlap. Readers can share a ring. Each result owns its rows.
class Ring final {
 public:
  // A cache can have gaps. A complete map must have one row at every key.
  static Ring Cache(std::span<const Row> rows) { return Ring(rows, false); }
  static Ring Complete(std::span<const Row> rows) { return Ring(rows, true); }

  std::optional<Row> Lookup(uint64_t key) const {
    const auto* hit = quorumkit_ring_lookup(ring_.get(), key);
    if (!hit) {
      return std::nullopt;
    }

    return From(*hit);
  }

  // Return each hit once in order of exclusive end, starting with zero.
  std::vector<Row> Overlaps(Range query) const {
    const auto count = quorumkit_ring_overlaps(ring_.get(), query.Native(), nullptr, 0);
    std::vector<quorumkit_row> hits(count);
    quorumkit_ring_overlaps(ring_.get(), query.Native(), hits.data(), count);

    std::vector<Row> result;
    result.reserve(count);
    for (const auto& row : hits) {
      result.push_back(From(row));
    }

    return result;
  }

 private:
  Ring(std::span<const Row> rows, bool complete) {
    std::vector<quorumkit_row> input;
    input.reserve(rows.size());
    for (const auto& row : rows) {
      input.push_back({row.range.Native(), row.group, row.generation});
    }

    quorumkit_ring* handle;
    switch (quorumkit_ring_create(input.data(), input.size(), complete, &handle)) {
      case QUORUMKIT_RING_OK:
        ring_.reset(handle);
        break;
      case QUORUMKIT_RING_NO_MEMORY:
        throw std::bad_alloc();
      default:
        throw std::invalid_argument("Overlapping rows or a gap in a complete map");
    }
  }

  static Row From(const quorumkit_row& row) { return {Range::From(row.range), row.group, row.generation}; }

  std::unique_ptr<quorumkit_ring, decltype(&quorumkit_ring_destroy)> ring_{nullptr, quorumkit_ring_destroy};
};

}  // namespace quorumkit::sharding

#endif
