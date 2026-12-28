// Exercise both sides of each limit and check the first failing event.
#include <cstdint>
#include <limits>

#include "check.hpp"
#include "witness/contracts/capacity.hpp"
#include "witness/contracts/monotonic.hpp"
#include "witness/session.hpp"

namespace {

using witness::Capacity;
using witness::Monotonic;
using witness::Session;
using witness::Status;
using witness::test::Check;
using Stream = witness::ResourceEvent<int>;

void ReuseStream() {
  Session<Stream> run;
  run.Record(Stream::Acquire(7));
  run.Record(Stream::Acquire(7));
  run.Record(Stream::Release(7));
  run.Record(Stream::Release(7));
  run.Record(Stream::Acquire(8));
  Check(run.Check(Capacity<int>{1}).Passed(), "Stream 8 should get the free slot");

  run.Record(Stream::Acquire(7));
  run.Record(Stream::Release(8));

  const auto result = run.Check(Capacity<int>{1});
  Check(result.status == Status::kViolation && result.through == 6, "Reopening stream 7 used a second slot");
  Check(run.Check(Capacity<int>{2}).Passed(), "Two slots should cover every step");
}

void ZeroSlots() {
  Session<Stream> run;
  run.Record(Stream::Release(7));
  run.Record(Stream::Acquire(7));

  const auto result = run.Check(Capacity<int>{0});
  Check(result.status == Status::kViolation && result.through == 2, "The first admission should exceed zero slots");
}

void Counter() {
  Session<int> offsets;
  offsets.Record(-1);
  offsets.Record(0);
  offsets.Record(0);
  Check(offsets.Check(Monotonic<int>{}).Passed(), "The counter can start at -1 and repeat zero");

  Session<std::uint64_t> terms;
  terms.Record(std::numeric_limits<std::uint64_t>::max());
  terms.Record(0);
  terms.Record(1);

  const auto result = terms.Check(Monotonic<std::uint64_t>{});
  Check(result.status == Status::kViolation && result.through == 2, "Wrapping to zero should break the rule");
}

}  // namespace

int main() {
  ReuseStream();
  ZeroSlots();
  Counter();
}
