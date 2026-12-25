#include "quorumkit/bpcon/verifier.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

#include "../../c/bpcon/vector.h"
#include "quorumkit/bpcon/voter.hpp"

namespace {

using quorumkit::bpcon::Certificate;
using quorumkit::bpcon::Drawing;
using quorumkit::bpcon::PublicKey;
using quorumkit::bpcon::Rejection;
using quorumkit::bpcon::VerifiedDecision;
using quorumkit::bpcon::Verify;

static_assert(!std::is_default_constructible_v<VerifiedDecision>);
static_assert(!std::is_constructible_v<VerifiedDecision, Drawing, uint64_t, std::string>);
static_assert(!std::is_convertible_v<Certificate, VerifiedDecision>);

Drawing Moon() {
  Drawing shop{"moon", 7, {}, 3};
  for (unsigned i = 0; i < 4; ++i) {
    PublicKey key;
    std::copy_n(kRoster[i], key.size(), key.begin());
    shop.voters.push_back(key);
  }
  return shop;
}

// Destroy both inputs before the caller inspects the result.
VerifiedDecision TakeHome() {
  auto shop = Moon();
  auto copy = std::to_array(kVotes);
  auto answer = Verify(shop, Certificate{copy});
  shop.group.clear();
  shop.voters.clear();
  copy.fill(0);
  return std::get<VerifiedDecision>(answer);
}

void WrongDrawing() {
  const Certificate receipt{kVotes};
  auto other = Moon();
  other.group = "mars";
  assert(std::get<Rejection>(Verify(other, receipt)) == Rejection::kWrongStatement);

  other = Moon();
  ++other.slot;
  assert(std::get<Rejection>(Verify(other, receipt)) == Rejection::kWrongStatement);

  other = Moon();
  ++other.configuration;
  assert(std::get<Rejection>(Verify(other, receipt)) == Rejection::kWrongStatement);

  other = Moon();
  std::swap(other.voters[0], other.voters[1]);
  assert(std::get<Rejection>(Verify(other, receipt)) == Rejection::kWrongStatement);
  other.voters[0] = other.voters[1];
  assert(std::get<Rejection>(Verify(other, receipt)) == Rejection::kInvalidDrawing);
  other.voters.resize(65);
  assert(std::get<Rejection>(Verify(other, receipt)) == Rejection::kInvalidDrawing);
}

void WrongReceipt() {
  auto copy = std::to_array(kVotes);
  const auto moon = Moon();
  assert(std::get<Rejection>(Verify(moon, {})) == Rejection::kMalformed);

  copy.back() ^= 1;
  assert(std::get<Rejection>(Verify(moon, {copy})) == Rejection::kBadSignature);
  copy[copy.size() - 1 - quorumkit::bpcon::Signature{}.size()] = 1;
  assert(std::get<Rejection>(Verify(moon, {copy})) == Rejection::kBadSigners);
}

}  // namespace

int main() {
  read_moon();
  auto ada = TakeHome();
  const auto winner = std::move(ada);
  assert(winner.drawing() == Moon());
  assert(ada.drawing() == winner.drawing() && ada.value() == winner.value());
  assert(winner.round() == 258 && winner.value() == std::string("Steve\0", 6));
  std::cout << winner.drawing().group << " slot " << winner.drawing().slot << ": " << winner.value().size()
            << " verified bytes\n";

  WrongDrawing();
  WrongReceipt();
}
