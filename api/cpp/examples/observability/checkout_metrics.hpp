#pragma once

#include <opentelemetry/metrics/meter.h>
#include <opentelemetry/metrics/sync_instruments.h>

#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <initializer_list>
#include <utility>
#include <variant>

namespace registry {

// How many calls did Alice make for one receipt? A lost reply and a retry
// give us two calls. Only the till knows how many fees it took.
enum class Call { kAbdRead, kAbdWrite, kPaxosRead, kPaxosSubmit, kRaftRead, kRaftSubmit };
enum class Failure { kRefused, kTimeout, kInterrupted, kUnknown, kFailed };

template <typename T>
using Answer = std::variant<T, Failure>;

class CheckoutMetrics {
 public:
  using Clock = std::chrono::steady_clock;

  explicit CheckoutMetrics(opentelemetry::metrics::Meter& meter, std::function<Clock::time_point()> now = Clock::now)
      : calls_(meter.CreateUInt64Counter("ExampleApplication.QuorumKit.Calls", "", "{call}")),
        duration_(meter.CreateDoubleHistogram("ExampleApplication.QuorumKit.CallDuration", "", "s")),
        now_(std::move(now)) {}

  // Run on the caller's thread. Return an Answer<T> after application.
  // A write that could still take effect must return Failure::kUnknown.
  template <typename Operation>
  auto Measure(Call call, Operation run) const {
    const auto start = now_();
    auto result = Run(call, start, run);

    const auto* failure = std::get_if<Failure>(&result);
    Record(call, start, failure ? Outcome(*failure) : "Success");
    return result;
  }

 private:
  template <typename Operation>
  auto Run(Call call, Clock::time_point start, Operation& run) const {
    try {
      return run();
    } catch (...) {
      Record(call, start, "Failed");
      throw;
    }
  }

  static const char* Outcome(Failure reason) {
    switch (reason) {
      case Failure::kRefused:
        return "Refused";
      case Failure::kTimeout:
        return "Timeout";
      case Failure::kInterrupted:
        return "Interrupted";
      case Failure::kUnknown:
        return "Unknown";
      case Failure::kFailed:
        return "Failed";
    }
    std::terminate();
  }

  static std::pair<const char*, const char*> Labels(Call call) {
    switch (call) {
      case Call::kAbdRead:
        return {"ABD", "Read"};
      case Call::kAbdWrite:
        return {"ABD", "Write"};
      case Call::kPaxosRead:
        return {"Paxos", "Read"};
      case Call::kPaxosSubmit:
        return {"Paxos", "Submit"};
      case Call::kRaftRead:
        return {"Raft", "Read"};
      case Call::kRaftSubmit:
        return {"Raft", "Submit"};
    }
    std::terminate();
  }

  void Record(Call call, Clock::time_point start, const char* outcome) const {
    const std::chrono::duration<double> elapsed = now_() - start;
    const auto [protocol, operation] = Labels(call);
    using Label = std::pair<opentelemetry::nostd::string_view, opentelemetry::common::AttributeValue>;
    const std::initializer_list<Label> labels = {
        {"Protocol", protocol}, {"Operation", operation}, {"Outcome", outcome}};

    calls_->Add(1, labels);
    duration_->Record(elapsed.count(), labels, opentelemetry::context::Context{});
  }

  opentelemetry::nostd::unique_ptr<opentelemetry::metrics::Counter<uint64_t>> calls_;
  opentelemetry::nostd::unique_ptr<opentelemetry::metrics::Histogram<double>> duration_;
  std::function<Clock::time_point()> now_;
};

}  // namespace registry
