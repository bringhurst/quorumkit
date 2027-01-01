// Can Bob show the conflict after the two read buffers have gone away?
#include <cassert>

#include "quorumkit/history.hpp"

namespace {
using namespace quorumkit::history;

// Move the first difference across both cuts. A later difference
// must never hide the first, even if the first record has no bytes.
void Cuts() {
  const std::vector<std::string> north{"7", "", "2", "1"};
  for (size_t changed = 0; changed < north.size(); ++changed) {
    std::vector<std::string> south{"7", "", "2", "9"};
    south[changed] = "3";
    const std::span<const std::string> a(north), b(south);

    for (size_t left = 0; left <= a.size(); ++left) {
      for (size_t right = 0; right <= b.size(); ++right) {
        Reading alice{7, 10, a.subspan(left), left, a.first(left)};
        Reading bob{7, 20, b.subspan(right), right, b.first(right)};
        const auto found = std::get<Conflict>(CheckLog(alice, bob));
        assert(found.offset == changed && found.left == north[changed] && found.right == "3");

        if (!left && !right) continue;
        alice.prior = {};
        bob.prior = {};
        const auto need = std::get<MissingPrefix>(CheckLog(alice, bob));
        assert(need.reader == (left ? 10 : 20) && need.length == (left ? left : right));
      }
    }
  }
}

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
  Cuts();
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
