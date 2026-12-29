#include <opentelemetry/metrics/async_instruments.h>
#include <opentelemetry/sdk/metrics/meter_provider.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

#include "quorumkit/paxos/driver.hpp"
#include "reader.hpp"

namespace {

namespace otel = opentelemetry;
namespace paxos = quorumkit::paxos;

// B stops to apply Steve. A's decision arrives another 512 times.
// Can C get a promise? Leave room for its prepare. Count only packets
// still in line. See Paxos Made Simple, sections 2.5 and 3.
struct Depth {
  int64_t slots;
  int64_t recovery;
};

void Check(bool ok) {
  if (!ok) {
    throw std::runtime_error("Unexpected Paxos reply or delivery");
  }
}

std::string To(paxos::Peer peer, const paxos::Step& step) {
  for (const auto& packet : step.outgoing) {
    if (packet.to == peer) {
      return packet.bytes;
    }
  }

  throw std::runtime_error("Missing packet");
}

std::array<Depth, 2> Run() {
  paxos::MemoryJournal first, second, third;
  auto a = paxos::Driver::Create({"orders", 0, {3, 2, 2}}, first);
  auto b = paxos::Driver::Create({"orders", 1, {3, 2, 2}}, second);
  auto c = paxos::Driver::Create({"orders", 2, {3, 2, 2}}, third);

  // A and C save the order. B learns it from the decision alone.
  const auto promise = c.Receive(0, To(2, a.Prepare()));
  (void)a.Receive(2, To(0, promise));

  const auto vote = c.Receive(0, To(2, a.Submit("Steve")));
  const auto decision = To(1, a.Receive(2, To(0, vote)));
  const auto delivery = b.Receive(0, decision);
  Check(delivery.ready.size() == 1 && delivery.ready.front().command == "Steve");

  // This host queues copies from A and a prepare from C separately.
  // The decision in the till has already left the input queue.
  std::deque<std::string> slots(512, decision);
  std::deque<std::string> recovery{To(1, c.Prepare())};

  auto capture = [&] { return Depth{static_cast<int64_t>(slots.size()), static_cast<int64_t>(recovery.size())}; };
  const auto backlog = capture();

  // Resume B and serve C before the first repeat. A duplicate gets
  // another reply. It must never reach the till a second time.
  (void)a.Receive(1, To(0, delivery));
  const auto reply = b.Receive(2, recovery.front());
  recovery.pop_front();

  (void)c.Receive(1, To(2, reply));
  Check(c.GetStatus().phase == paxos::Phase::kLeader);

  while (!slots.empty()) {
    const auto again = b.Receive(0, slots.front());
    slots.pop_front();

    Check(again.ready.empty());
    (void)a.Receive(1, To(0, again));
  }

  Check(b.GetStatus().delivered == 1);
  return {backlog, capture()};
}

void Observe(otel::metrics::ObserverResult result, void* state) {
  using Observer = otel::nostd::shared_ptr<otel::metrics::ObserverResultT<int64_t>>;
  const auto& observer = otel::nostd::get<Observer>(result);
  const auto depth = *static_cast<const Depth*>(state);

  observer->Observe(depth.slots, {{"Peer", "counter"}, {"Protocol", "Paxos"}, {"Queue", "Slots"}});
  observer->Observe(depth.recovery, {{"Peer", "counter"}, {"Protocol", "Paxos"}, {"Queue", "Recovery"}});
}

void Report(std::array<Depth, 2> samples, std::array<const char*, 2> predictions) {
  // This reader only collects on demand. Keep the copy still until it returns.
  Depth latest{};
  auto reader = std::make_shared<shop::Reader>();
  shop::sdk::MeterProvider provider;
  provider.AddMetricReader(reader);

  auto meter = provider.GetMeter("org.quorumkit.registry");
  auto depth = meter->CreateInt64ObservableGauge("ExampleApplication.QuorumKit.QueueDepth", "", "{packet}");
  depth->AddCallback(Observe, &latest);

  for (size_t i = 0; i < samples.size(); ++i) {
    latest = samples[i];
    if (predictions[i]) {
      reader->Check(predictions[i]);
    } else {
      std::cout << reader->CollectRows();
    }
  }

  depth->RemoveCallback(Observe, &latest);
  if (!reader->CollectRows().empty()) {
    throw std::runtime_error("Queue still on the chart after close");
  }
}

}  // namespace

int main(int argc, char** argv) {
  try {
    std::array<const char*, 2> predictions{};
    if (argc == 3) {
      predictions = {argv[1], argv[2]};
    }

    std::async(std::launch::async, Report, Run(), predictions).get();
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
