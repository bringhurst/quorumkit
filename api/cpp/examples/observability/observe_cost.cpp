#include <opentelemetry/sdk/metrics/meter_provider.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "checkout_metrics.hpp"
#include "host_metrics.hpp"
#include "quorumkit/paxos/driver.hpp"
#include "reader.hpp"

namespace {

namespace paxos = quorumkit::paxos;
using registry::CheckoutMetrics;
using registry::HostSamples;
using Clock = std::chrono::steady_clock;

// What does a chart cost Alice? Each fee takes four packets and two
// saves. Give both runs the same requests in the same slots. Time the
// reporter on its own thread.
constexpr size_t kGroups = 100;
constexpr size_t kRequests = 100;

void Check(bool ok) {
  if (!ok) {
    throw std::runtime_error("Unexpected request or measurement");
  }
}

struct Times {
  std::vector<int64_t> ns;

  void Stop(Clock::time_point start) {
    const auto elapsed = Clock::now() - start;
    ns.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
  }

  void Print(std::string_view name) {
    Check(ns.size() == kGroups * kRequests);
    std::ranges::sort(ns);

    std::cout << name << " n=" << ns.size() << " p50_ns=" << ns.at(ns.size() / 2 - 1)
              << " p99_ns=" << ns.at(ns.size() * 99 / 100 - 1) << '\n';
  }
};

class Notebook final : public paxos::Journal {
 public:
  HostSamples* samples = nullptr;

  std::optional<Contents> Load() override { return disk_.Load(); }

  void Save(Update update) override {
    auto write = [&] { disk_.Save(std::move(update)); };

    if (samples) {
      samples->Save(update.data.size(), write);
    } else {
      write();
    }
  }

 private:
  paxos::MemoryJournal disk_;
};

// Each copy costs a dollar. Match the request before issuing a receipt.
struct Till {
  size_t charges = 0;

  void Apply(const paxos::Step& step, const std::string& request) {
    Check(step.ready.size() == 1 && step.ready.front().slot == charges + 1 && step.ready.front().command == request);
    ++charges;
  }
};

paxos::Step Deliver(paxos::Driver& peer, paxos::Peer sender, const paxos::Step& step, HostSamples* samples) {
  Check(step.outgoing.size() == 1 && step.outgoing.front().to == 1 - sender);
  const auto& bytes = step.outgoing.front().bytes;

  if (samples) {
    samples->Packet(bytes.size(), true);
  }

  return peer.Receive(sender, bytes);
}

// Start the clock after preparation. Stop when both tills have applied
// the request and A has heard back. There is no outstanding work at either peer.
void Charge(const std::string& group, Times& times, const CheckoutMetrics* calls, std::vector<HostSamples>& batches) {
  Till counter, copy;
  Notebook first, second;
  auto a = paxos::Driver::Create({group, 0, {2, 2, 2}}, first);
  auto b = paxos::Driver::Create({group, 1, {2, 2, 2}}, second);

  const auto promise = Deliver(b, 0, a.Prepare(), nullptr);
  Check(Deliver(a, 1, promise, nullptr).outgoing.empty());

  for (size_t slot = 1; slot <= kRequests; ++slot) {
    const std::string request(64, static_cast<char>(slot));
    HostSamples* samples = nullptr;

    auto submit = [&]() -> registry::Answer<size_t> {
      const auto attempt = a.Submit(request);
      Check(attempt.submitted == slot);

      const auto vote = Deliver(b, 0, attempt, samples);
      const auto decision = Deliver(a, 1, vote, samples);
      counter.Apply(decision, request);

      const auto heard = Deliver(b, 0, decision, samples);
      copy.Apply(heard, request);
      Check(Deliver(a, 1, heard, samples).outgoing.empty());

      return counter.charges;
    };

    const auto start = Clock::now();
    if (calls) {
      samples = &batches.emplace_back(HostSamples::Protocol::kPaxos);
      first.samples = samples;
      second.samples = samples;
    }

    const auto answer = calls ? calls->Measure(registry::Call::kPaxosSubmit, submit) : submit();
    times.Stop(start);
    Check(std::get<size_t>(answer) == slot && copy.charges == slot);
  }

  Check(first.Load().value().cursor.sequence == kRequests + 2);
  Check(second.Load().value().cursor.sequence == kRequests + 2);
}

void Measure() {
  auto reader = std::make_shared<registry::Reader>();
  registry::sdk::MeterProvider provider;
  provider.AddMetricReader(reader);

  auto meter = provider.GetMeter("org.quorumkit.registry");
  CheckoutMetrics calls(*meter);
  registry::HostMetrics reporter(*meter);

  Times off, on, report;
  std::vector<HostSamples> batches;
  batches.reserve(kGroups * kRequests);

  // Alternate which run goes first. Keep the group name length fixed
  // so every vote and every packet has the same cost in bytes.
  for (size_t i = 0; i < kGroups; ++i) {
    const auto group = "cost-" + std::to_string(100 + i);
    for (bool enabled : {i % 2 == 0, i % 2 != 0}) {
      Charge(group, enabled ? on : off, enabled ? &calls : nullptr, batches);
    }
  }

  Check(batches.size() == kGroups * kRequests);
  std::async(std::launch::async, [&] {
    for (const auto& batch : batches) {
      const auto start = Clock::now();
      reporter.Record(batch);
      report.Stop(start);
    }
  }).get();

  off.Print("off");
  on.Print("on");
  report.Print("report");

  const auto rows = reader->CollectRows();
  std::cout << rows;

  // A hundred group names still give six points. The two histograms
  // end with measured seconds. Check their counts and every byte total.
  Check(std::ranges::count(rows, '\n') == 6);
  for (const auto* point :
       {"Calls {call} Operation=Submit Outcome=Success Protocol=Paxos 10000\n",
        "CallDuration s Operation=Submit Outcome=Success Protocol=Paxos 10000 ",
        "PacketsSent {packet} Protocol=Paxos 40000\n", "PacketBytesSent By Protocol=Paxos 4220000\n",
        "SaveBytes By Outcome=Success Protocol=Paxos 3600000\n",
        "SaveDuration s Outcome=Success Protocol=Paxos 20000 "}) {
    Check(rows.find(std::string("ExampleApplication.QuorumKit.") + point) != std::string::npos);
  }
}

}  // namespace

int main() {
  try {
    Measure();
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
