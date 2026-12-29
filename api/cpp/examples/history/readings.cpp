// Did both offices see the same correction on file 1042?
#include <array>
#include <iostream>
#include <string>

#include "quorumkit/history.hpp"

using namespace quorumkit::history;

int main() {
  const std::array<std::string, 2> alice{"Dave", "Steve"};
  const std::array<std::string, 2> bob{"Dave", "Shirley"};
  const Reading north{7, 10, alice};

  const auto compare = [&](Reading south) {
    const auto result = CheckLog(north, south);
    if (const auto* match = std::get_if<Agreement>(&result)) {
      std::cout << "Matching records: " << match->length << '\n';
    } else if (const auto* conflict = std::get_if<Conflict>(&result)) {
      std::cout << "Conflict at offset " << conflict->offset << '\n';
    } else {
      std::cout << "Missing records: " << std::get<MissingPrefix>(result).length << '\n';
    }
  };

  const auto records = std::span(bob);
  compare({7, 20, records.first(1)});
  compare({7, 20, records});

  // Bob's first record now lives in the archive.
  compare({7, 20, records.last(1), 1});
  compare({7, 20, records.last(1), 1, records.first(1)});
}
