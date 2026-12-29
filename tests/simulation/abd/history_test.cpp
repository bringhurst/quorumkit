#include "history.hpp"

#include <cassert>
#include <string>
#include <variant>
#include <vector>

namespace quorumkit::abd::test {
namespace {

// How many names can one interrupted write explain? Run the two trips
// in lean/examples/abd/Sign.lean again using only calls and their answers.
constexpr Request kAlice{0, 1};
constexpr Request kBob{1, 1};
constexpr Request kCarol{2, 1};

void InterruptedWrite() {
  History tape("Gale");
  tape.BeginWrite(kAlice, "Steve");
  tape.BeginRead(kBob);
  tape.Read(kBob, "Steve");
  assert(std::get<Witness>(tape.Check()).order == std::vector({kAlice, kBob}));

  tape.BeginRead(kCarol);
  auto early = tape;
  early.Read(kCarol, "Gale");
  early.LoseReply(kAlice);
  const auto conflict = std::get<Conflict>(early.Check());
  assert(conflict.request == kCarol && conflict.through == 5);

  tape.Read(kCarol, "Steve");
  tape.LoseReply(kAlice);
  assert(std::get<Witness>(tape.Check()).order == std::vector({kAlice, kBob, kCarol}));
}

void Overlap() {
  // Try Alice first. The search has to come back to the same two writes
  // in the other order. Its cache needs the value as well as the set.
  History sign("Gale");
  sign.BeginWrite(kAlice, "Steve");
  sign.BeginWrite(kBob, "Shirley");
  sign.Written(kAlice);
  sign.Written(kBob);
  sign.BeginRead(kCarol);
  sign.Read(kCarol, "Steve");
  assert(std::get<Witness>(sign.Check()).order == std::vector({kBob, kAlice, kCarol}));

  sign.BeginWrite({0, 2}, "Steve");
  sign.Written({0, 2});
  sign.BeginRead({1, 2});
  assert(std::get<Witness>(sign.Check()).order.size() == 4);
}

void LostOrRejected() {
  History sign("Gale");
  sign.BeginWrite(kAlice, "");
  auto rejected = sign;
  rejected.Reject(kAlice);
  rejected.BeginRead(kBob);
  rejected.Read(kBob, "");
  assert(std::get<Conflict>(rejected.Check()).request == kBob);

  sign.LoseReply(kAlice);
  sign.BeginRead(kBob);
  sign.Read(kBob, "Gale");
  assert(std::get<Witness>(sign.Check()).order == std::vector{kBob});
  sign.BeginRead(kCarol);
  sign.Read(kCarol, "");
  assert(std::get<Witness>(sign.Check()).order == std::vector({kBob, kAlice, kCarol}));
}

void IndependentSigns() {
  History front("Gale");
  History back("Gale");
  front.BeginWrite(kAlice, std::string("A\0B", 3));
  front.Written(kAlice);
  front.BeginRead(kBob);
  back.BeginRead(kBob);
  back.Read(kBob, "Gale");
  front.Read(kBob, std::string("A\0B", 3));
  assert(std::get<Witness>(front.Check()).order.size() == 2);
  assert(std::get<Witness>(back.Check()).order.size() == 1);

  back.BeginRead(kCarol);
  back.Read(kCarol, std::string("A\0B", 3));
  assert(std::get<Conflict>(back.Check()).request == kCarol);
}

void MalformedHistory() {
  History sign("Gale");
  sign.BeginRead(kBob);
  try {
    sign.Written(kBob);
    assert(false);
  } catch (const std::logic_error&) {
  }
  sign.Read(kBob, "Gale");

  try {
    sign.Reject(kBob);
    assert(false);
  } catch (const std::logic_error&) {
  }
  try {
    sign.BeginRead(kBob);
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
