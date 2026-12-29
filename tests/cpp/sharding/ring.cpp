// Remove any subset of up to twelve rows. The remaining keys must still
// reach their original groups. Compute the reference cuts in 128 bits.
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <stdexcept>
#include <vector>

#include "quorumkit/sharding.hpp"

namespace {
using quorumkit::sharding::Count;
using quorumkit::sharding::Range;
using quorumkit::sharding::Ring;
using quorumkit::sharding::Row;

void Boundaries() {
  const Range all{0, 0};
  const Range across{UINT64_MAX, 1};
  assert(all.Width() == Count::Full());
  assert(across.Width() == Count{2});
  assert(across.Within(all) && across.Overlaps(all));
  assert(across.Contains(UINT64_MAX) && across.Contains(0) && !across.Contains(1));
  assert(!across.Split(UINT64_MAX) && !across.Split(1));
  assert(!across.Join(all));

  const auto [left, right] = across.Split(0).value();
  assert(left.Join(right) == across);
  assert(left == Range::Partition(Count::Full(), UINT64_MAX));
  assert(right == Range::Partition(Count::Full(), 0));

  try {
    Range::Partition({3}, 3);
    assert(false);
  } catch (const std::invalid_argument&) {
  }

  const Row rows[] = {{all, 7, 4}, {across, 8, 1}};
  try {
    Ring::Cache(rows);
    assert(false);
  } catch (const std::invalid_argument&) {
  }

  const auto hit = Ring::Complete(std::span(rows).first(1)).Lookup(0);
  assert(hit == rows[0]);
}

void Subsets(unsigned count) {
  constexpr auto size = static_cast<unsigned __int128>(1) << 64;
  std::vector<Row> rows;
  unsigned __int128 start = 0;
  for (unsigned i = 0; i < count; ++i) {
    const auto stop = start + size / count + (i < size % count);
    const Range arc{static_cast<uint64_t>(start), static_cast<uint64_t>(stop)};
    assert(arc == Range::Partition({count}, i));
    rows.push_back({arc, i, 7});
    start = stop;
  }
  assert(start == size);

  for (unsigned mask = 0; mask < (1u << count); ++mask) {
    std::vector<Row> present;
    for (const auto& row : rows) {
      if ((mask >> row.group) & 1) {
        present.push_back(row);
      }
    }

    const auto ring = Ring::Cache(present);
    try {
      Ring::Complete(present);
      assert(present.size() == count);
    } catch (const std::invalid_argument&) {
      assert(present.size() != count);
    }

    for (unsigned i = 0; i < count; ++i) {
      const auto& row = rows[i];
      const bool owned = (mask >> i) & 1;
      for (auto key : {row.range.start, row.range.start + 1, row.range.stop - 1}) {
        const auto hit = ring.Lookup(key);
        assert(hit.has_value() == owned);
        assert(!hit || *hit == row);
      }

      // Walk each possible number of consecutive rows. The final query
      // visits the whole ring. A missing row contributes no hit.
      std::vector<Row> expected;
      for (unsigned step = 0; step < count; ++step) {
        const auto& next = rows[(i + step) % count];
        if ((mask >> next.group) & 1) {
          expected.push_back(next);
          std::ranges::sort(expected, {}, [](const Row& r) { return r.range.stop; });
        }

        assert(ring.Overlaps({row.range.start, next.range.stop}) == expected);
      }
    }
  }
}
}  // namespace

int main() {
  Boundaries();
  for (unsigned count = 1; count <= 12; ++count) {
    Subsets(count);
  }
}
