// All three streams close. Did the broker ever need a third slot?
#include <cstdlib>
#include <iostream>

#include "witness/contracts/capacity.hpp"
#include "witness/session.hpp"

namespace {

using Stream = witness::ResourceEvent<int>;

// Open the third stream before the first one closes.
void Serve(witness::Sink<Stream> sink) {
  sink.Emit(Stream::Acquire(41));
  sink.Emit(Stream::Acquire(42));
  sink.Emit(Stream::Acquire(43));

  sink.Emit(Stream::Release(41));
  sink.Emit(Stream::Release(42));
  sink.Emit(Stream::Release(43));
}

}  // namespace

int main() {
  witness::Session<Stream> run;
  Serve(run.GetSink());

  const auto two = run.Check(witness::Capacity<int>{2});
  const auto three = run.Check(witness::Capacity<int>{3});

  if (two.status != witness::Status::kViolation || two.through != 3 || !three.Passed()) {
    std::cerr << "Expected the third admission to need a third slot.\n";
    return EXIT_FAILURE;
  }

  std::cout << "Two slots: limit exceeded at event " << two.through << '\n';
  std::cout << "Three slots: passed all " << three.through << " events\n";
}
