// Can Bob show the conflict after the two read buffers have gone away?
#include <cassert>

#include "quorumkit/history.hpp"

namespace {
using namespace quorumkit::history;

Verdict Compare() {
  const std::vector<std::string> north{"Dave", std::string("Steve\0", 6)};
  const std::vector<std::string> south{"Dave"};
  const std::vector<std::string> later{"Steve"};

  const Reading alice{7, 10, north};
  const Reading bob{7, 20, south};
  assert(std::get<Agreement>(CheckLog(alice, bob)).length == 1);

  Reading compacted{7, 20, later, 1};
  const auto need = std::get<MissingPrefix>(CheckLog(alice, compacted));
  assert(need.reader == 20 && need.length == 1);

  compacted.prior = south;
  return CheckLog(alice, compacted);
}
}  // namespace

int main() {
  const auto mismatch = std::get<Conflict>(Compare());
  assert(mismatch.offset == 1 && mismatch.first == 10 && mismatch.second == 20);
  assert(mismatch.left == std::string("Steve\0", 6) && mismatch.right == "Steve");

  try {
    CheckLog({7, 10, {}}, {8, 20, {}});
    assert(false);
  } catch (const std::invalid_argument&) {
    // The same offset in a different log has no bearing on this write.
  }
}
