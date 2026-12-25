#include "history.hpp"

#include <cassert>
#include <string>
#include <variant>
#include <vector>

namespace quorumkit::abd::test {
namespace {

// How many names can one interrupted write explain? Run the two trips
// in lean/examples/abd/Sign.lean again using only calls and their answers.
constexpr Request kAda{0, 1};
constexpr Request kBo{1, 1};
constexpr Request kCharlie{2, 1};

void InterruptedWrite() {
  History shop("Moon");
  shop.BeginWrite(kAda, "Steve");
  shop.BeginRead(kBo);
  shop.Read(kBo, "Steve");
  assert(std::get<Witness>(shop.Check()).order == std::vector({kAda, kBo}));

  shop.BeginRead(kCharlie);
  auto early = shop;
  early.Read(kCharlie, "Moon");
  early.LoseReply(kAda);
  const auto conflict = std::get<Conflict>(early.Check());
  assert(conflict.request == kCharlie && conflict.through == 5);

  shop.Read(kCharlie, "Steve");
  shop.LoseReply(kAda);
  assert(std::get<Witness>(shop.Check()).order == std::vector({kAda, kBo, kCharlie}));
}

void Overlap() {
  // Try Ada first. The search has to come back to the same two writes
  // in the other order. Its cache needs the value as well as the set.
  History sign("Moon");
  sign.BeginWrite(kAda, "Steve");
  sign.BeginWrite(kBo, "Shirley");
  sign.Written(kAda);
  sign.Written(kBo);
  sign.BeginRead(kCharlie);
  sign.Read(kCharlie, "Steve");
  assert(std::get<Witness>(sign.Check()).order == std::vector({kBo, kAda, kCharlie}));

  sign.BeginWrite({0, 2}, "Steve");
  sign.Written({0, 2});
  sign.BeginRead({1, 2});
  assert(std::get<Witness>(sign.Check()).order.size() == 4);
}

void LostOrRejected() {
  History sign("Moon");
  sign.BeginWrite(kAda, "");
  auto rejected = sign;
  rejected.Reject(kAda);
  rejected.BeginRead(kBo);
  rejected.Read(kBo, "");
  assert(std::get<Conflict>(rejected.Check()).request == kBo);

  sign.LoseReply(kAda);
  sign.BeginRead(kBo);
  sign.Read(kBo, "Moon");
  assert(std::get<Witness>(sign.Check()).order == std::vector{kBo});
  sign.BeginRead(kCharlie);
  sign.Read(kCharlie, "");
  assert(std::get<Witness>(sign.Check()).order == std::vector({kBo, kAda, kCharlie}));
}

void IndependentSigns() {
  History front("Moon");
  History back("Moon");
  front.BeginWrite(kAda, std::string("A\0B", 3));
  front.Written(kAda);
  front.BeginRead(kBo);
  back.BeginRead(kBo);
  back.Read(kBo, "Moon");
  front.Read(kBo, std::string("A\0B", 3));
  assert(std::get<Witness>(front.Check()).order.size() == 2);
  assert(std::get<Witness>(back.Check()).order.size() == 1);

  back.BeginRead(kCharlie);
  back.Read(kCharlie, std::string("A\0B", 3));
  assert(std::get<Conflict>(back.Check()).request == kCharlie);
}

void MalformedHistory() {
  History sign("Moon");
  sign.BeginRead(kBo);
  try {
    sign.Written(kBo);
    assert(false);
  } catch (const std::logic_error&) {
  }
  sign.Read(kBo, "Moon");

  try {
    sign.Reject(kBo);
    assert(false);
  } catch (const std::logic_error&) {
  }
  try {
    sign.BeginRead(kBo);
    assert(false);
  } catch (const std::logic_error&) {
  }
}

}  // namespace
}  // namespace quorumkit::abd::test

int main() {
  using namespace quorumkit::abd::test;
  InterruptedWrite();
  Overlap();
  LostOrRejected();
  IndependentSigns();
  MalformedHistory();
}
