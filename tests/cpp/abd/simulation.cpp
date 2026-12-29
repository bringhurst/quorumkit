#include "quorumkit/abd/simulation.hpp"

#include <cassert>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>

namespace {

using namespace std::chrono_literals;
using namespace quorumkit::abd;

template <class Error, class Call>
void Expect(Call call) {
  try {
    call();
    assert(false);
  } catch (const Error&) {
  }
}

void InterruptedWrite() {
  // Only the front desk saves the correction. Bob's read must copy
  // Steve to the north office before the front desk goes offline again.
  Simulation registry(3, 0, "Dave");
  registry.Crash(1);
  registry.Crash(2);
  const auto alice = registry.BeginWrite(0, "Steve");
  assert(!registry.Wait(alice, 100ms));
  Expect<Busy>([&] { (void)registry.BeginWrite(0, "Shirley"); });

  registry.Crash(0);
  registry.Restart(0);
  registry.Restart(1);
  Expect<std::invalid_argument>([&] { (void)registry.Wait(alice, 100ms); });
  Expect<NotWriter>([&] { (void)registry.BeginWrite(1, "Shirley"); });
  const auto bob = registry.Wait(registry.BeginRead(1), 100ms);
  assert(bob && bob->value == "Steve");

  registry.Crash(0);
  registry.Restart(2);
  const auto carol = registry.Wait(registry.BeginRead(2), 100ms);
  assert(carol && carol->value == "Steve" && carol->tag == bob->tag);
}

void PendingRead() {
  Simulation registry(3, 0, "Dave");
  const auto old = registry.BeginRead(1);
  assert(!registry.Wait(old, 1ms));
  registry.Crash(1);
  registry.Restart(1);

  // Replies to the old call can still arrive. Only the next request
  // number can finish this read on the restarted machine.
  const auto next = registry.BeginRead(1);
  assert(next.Id().sequence == old.Id().sequence + 1);
  Expect<std::invalid_argument>([&] { (void)registry.Wait(old, 100ms); });
  const auto answer = registry.Wait(next, 100ms);
  assert(answer && answer->request == next.Id() && answer->value == "Dave");

  std::string bytes("S\0\xff", 3);
  const auto alice = registry.BeginWrite(0, bytes);
  bytes.clear();
  assert(!registry.Wait(alice, 1ms));
  const auto tag = registry.Wait(alice, 100ms);
  const auto updated = registry.Wait(registry.BeginRead(1), 100ms);
  assert(updated && updated->tag == tag && updated->value == std::string("S\0\xff", 3));
  assert(answer->value == "Dave");
}

void Race(uint64_t seed) {
  Simulation registry(3, std::nullopt, "Dave", seed);
  const auto alice = registry.BeginWrite(0, "Steve");
  const auto bob = registry.BeginWrite(1, "Shirley");
  const auto a = registry.Wait(alice, 100ms);
  const auto b = registry.Wait(bob, 100ms);
  assert(a && a->writer == 0 && b && b->writer == 1);

  // Writers can reserve the same counter. The writer ID breaks a tie.
  const auto first = std::tie(a->counter, a->writer) > std::tie(b->counter, b->writer);
  const auto read = registry.Wait(registry.BeginRead(2), 100ms);
  assert(read && read->tag == (first ? a : b));
  assert(read->value == (first ? "Steve" : "Shirley"));
}

void Scope() {
  Expect<std::invalid_argument>([] { Simulation invalid(1, UINT64_MAX, "Dave"); });
  Simulation registry(1, 0, "");
  Simulation archive(1, 0, "");
  const auto local = registry.BeginRead(0);
  const auto other = archive.BeginRead(0);
  assert(local.Id() == other.Id());
  Expect<std::invalid_argument>([&] { (void)registry.Wait(other, 100ms); });
  Expect<std::invalid_argument>([&] { (void)registry.Wait(local, 0ms); });

  std::thread wrong([&] { Expect<std::logic_error>([&] { (void)registry.Wait(local, 100ms); }); });
  wrong.join();
  assert(registry.Wait(local, 100ms).value().value.empty());
}

}  // namespace

int main() {
  InterruptedWrite();
  PendingRead();
  Scope();

  for (uint64_t seed = 0; seed < 32; ++seed) {
    Race(seed);
  }
}
