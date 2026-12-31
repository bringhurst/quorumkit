// The operator still has the December recovery key. Does it open the
// original part after rotation? Check the entire name before parsing it.
#include "protection.hpp"

#include <array>
#include <cassert>
#include <stdexcept>

namespace {

using namespace quorumkit::backup;

void Rejected(const Key& name, Protection protection, std::string_view object) {
  try {
    (void)Unseal(name, protection, object);
    assert(false);
  } catch (const std::runtime_error&) {
  }
}

void Rotation() {
  // Synthetic inputs for this local round trip only.
  const std::array<unsigned char, 32> december{1, 2, 3};
  const std::array<unsigned char, 32> january{4, 5, 6};
  const Protection old{"december", december};
  const Protection current{"january", january};
  const Key name{"fees", "first", 0};
  const std::string payload("7\0\xff", 3);
  const auto saved = Seal(name, old, payload);
  const auto next = Seal({"fees", "second", 0}, current, "9");
  assert(Unseal({"fees", "second", 0}, current, next) == "9");
  assert(saved.size() == payload.size() + kOverhead);
  assert(Unseal(name, old, saved) == payload);

  Rejected(name, {"december", january}, saved);
  Rejected(name, {"january", december}, saved);
  Rejected({"other", "first", 0}, old, saved);
  Rejected({"fees", "second", 0}, old, saved);
  Rejected({"fees", "first", 1}, old, saved);
  Rejected({"fees", "first", {}}, old, saved);
  for (size_t i = 0; i < saved.size(); ++i) {
    Rejected(name, old, std::string_view(saved).substr(0, i));
    auto damaged = saved;
    damaged[i] ^= 1;
    Rejected(name, old, damaged);
  }
  Rejected(name, old, saved + "x");

  const Key manifest{"fees", "first", {}};
  const auto empty = Seal(manifest, old, {});
  assert(empty.size() == kOverhead && Unseal(manifest, old, empty).empty());
  const std::string full(8 * 1024 * 1024, '7');
  assert(Unseal(name, old, Seal(name, old, full)) == full);
}

}  // namespace

int main() { Rotation(); }
