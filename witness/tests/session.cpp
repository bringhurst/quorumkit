// Check the order seen by two observers and the effect of a lost event.
#include "witness/session.hpp"

#include <stdexcept>

#include "check.hpp"

namespace {

using witness::Session;
using witness::Status;
using witness::test::Check;

struct CountUp {
  int next = 1;

  bool Observe(int value) { return value == next++; }
};

void TwoObservers() {
  witness::Sink<int> off;
  Check(!off.Enabled(), "A default sink should be off");
  off.Emit(9);

  Session<int> run;
  const auto a = run.GetSink();
  const auto b = a;
  Check(b.Enabled(), "A copied sink should reach the session");
  Check(run.Check(CountUp{}).status == Status::kEmpty, "An empty run should report no coverage");

  int value = 1;
  a.Emit(value);
  value = 2;
  b.Emit(value);

  CountUp rule;
  const auto result = run.Check(rule);
  Check(result.Passed() && result.through == 2, "Both observations should arrive in order");
  Check(run.Check(rule).Passed(), "Each replay should start at one");
}

void MissingEvent() {
  Session<int> run;
  auto sink = run.GetSink();
  sink.Emit(1);
  run.MarkGap();
  sink.Emit(3);

  const auto result = run.Check(CountUp{});
  Check(result.status == Status::kIncomplete && result.through == 1, "Recording should stop at the gap");

  Session<int> broken;
  broken.Record(2);
  broken.MarkGap();
  Check(broken.Check(CountUp{}).status == Status::kViolation, "The first event already broke the rule");
}

struct FailedCopy {
  FailedCopy() = default;
  FailedCopy(const FailedCopy&) { throw std::runtime_error("copy failed"); }
};

void RecordingFailure() {
  struct Accept {
    bool Observe(const FailedCopy&) { return true; }
  };

  Session<FailedCopy> run;
  run.GetSink().Emit(FailedCopy{});

  const auto result = run.Check(Accept{});
  Check(result.status == Status::kIncomplete && result.through == 0, "A failed copy should leave a gap");
}

}  // namespace

int main() {
  TwoObservers();
  MissingEvent();
  RecordingFailure();
}
