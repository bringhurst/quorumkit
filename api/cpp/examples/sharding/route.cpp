// Can Alice send the correction for file 1042 to group 9?
#include <array>
#include <iostream>
#include <span>

#include "quorumkit/sharding.hpp"

using quorumkit::sharding::Ring;
using quorumkit::sharding::Row;

int main() {
  const std::array rows{Row{{0, 1042}, 5, 1}, Row{{1042, 1046}, 7, 2}, Row{{1046, 0}, 9, 2}};

  // The cache has only the last row. Fetch the map on a miss.
  const auto cache = Ring::Cache(std::span(rows).last(1));
  std::cout << (cache.Lookup(1042) ? "Cache hit\n" : "Cache miss\n");

  const auto map = Ring::Complete(rows);
  std::cout << "File 1042: group " << map.Lookup(1042).value().group << '\n';

  for (const auto& hit : map.Overlaps({1042, 1047})) {
    std::cout << "Contact group " << hit.group << '\n';
  }
}
