#include <opentelemetry/exporters/ostream/metric_exporter_factory.h>
#include <opentelemetry/exporters/ostream/span_exporter_factory.h>
#include <opentelemetry/metrics/async_instruments.h>
#include <opentelemetry/sdk/metrics/export/periodic_exporting_metric_reader.h>
#include <opentelemetry/sdk/metrics/meter_provider.h>
#include <opentelemetry/sdk/trace/simple_processor.h>
#include <opentelemetry/sdk/trace/tracer_provider.h>
#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#include "memory_storage.hpp"
#include "quorumkit/raft/driver.hpp"
#include "reader.hpp"

namespace {

namespace otel = opentelemetry;
using quorumkit::raft::Role;
using namespace std::chrono_literals;

// Can the two charts disagree about an election? Capture everything in
// one view on the driver thread. Keep its copy still through collection.
struct Sample {
  Role role;
  int64_t is_leader;
  int64_t term;
  int64_t apply_lag;
  int64_t snapshot_index;
  int64_t peers_with_errors;
};

int64_t GaugeValue(uint64_t value) {
  constexpr auto max = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
  return static_cast<int64_t>(std::min(value, max));
}

Sample Capture(const quorumkit::raft::ReplicaView& view) {
  return {.role = view.role,
          .is_leader = view.role == Role::kLeader,
          .term = GaugeValue(view.term),
          .apply_lag = GaugeValue(view.committed - std::min(view.committed, view.applied)),
          .snapshot_index = GaugeValue(view.snapshot.index),
          .peers_with_errors =
              std::ranges::count_if(view.replication, [](const auto& peer) { return peer.consecutive_errors != 0; })};
}

const char* RoleName(Role role) {
  switch (role) {
    case Role::kFollower:
      return "follower";
    case Role::kCandidate:
      return "candidate";
    case Role::kLeader:
      return "leader";
  }

  std::terminate();
}

void ObserveValue(otel::metrics::ObserverResult result, void* state) {
  using Observer = otel::nostd::shared_ptr<otel::metrics::ObserverResultT<int64_t>>;

  // The chart follows the counter through elections and restarts.
  otel::nostd::get<Observer>(result)->Observe(*static_cast<const int64_t*>(state), {{"Peer", "counter"}});
}

auto Observe(otel::metrics::Meter& meter, Sample& sample) {
  const std::string prefix = "ExampleApplication.QuorumKit.";
  auto term = meter.CreateInt64ObservableGauge(prefix + "RaftTerm", "", "{term}");
  auto lag = meter.CreateInt64ObservableGauge(prefix + "RaftApplyLag",
                                              "Committed entries waiting for the state machine", "{entry}");
  auto snapshot = meter.CreateInt64ObservableGauge(prefix + "RaftSnapshotIndex", "", "{index}");
  auto leader = meter.CreateInt64ObservableGauge(prefix + "RaftIsLeader", "", "1");

  term->AddCallback(ObserveValue, &sample.term);
  lag->AddCallback(ObserveValue, &sample.apply_lag);
  snapshot->AddCallback(ObserveValue, &sample.snapshot_index);
  leader->AddCallback(ObserveValue, &sample.is_leader);

  return std::array{term, lag, snapshot, leader};
}

// Both log positions exceed the largest signed gauge. Subtract first
// and the three entries still waiting to apply show up on both charts.
void CheckHighIndexes(const char* prediction) {
  quorumkit::raft::ReplicaView view{};
  view.role = Role::kLeader;
  view.term = UINT64_MAX;
  view.committed = UINT64_MAX;
  view.applied = UINT64_MAX - 3;
  view.snapshot.index = UINT64_MAX - 4;

  auto sample = Capture(view);
  auto reader = std::make_shared<shop::Reader>();
  shop::sdk::MeterProvider provider;
  provider.AddMetricReader(reader);
  auto meter = provider.GetMeter("quorumkit");
  const auto gauges = Observe(*meter, sample);
  reader->Check(prediction);
}

void ReportRole(const Sample& sample, otel::trace::Tracer& tracer, spdlog::logger& logger) {
  const auto* role = RoleName(sample.role);
  auto span = tracer.StartSpan("quorumkit.replica.role_observed");
  span->SetAttribute("raft.term", sample.term);
  span->SetAttribute("raft.role", otel::nostd::string_view(role));
  span->End();

  const auto message = "raft role observed term=" + std::to_string(sample.term) + " role=" + role;
  logger.log(spdlog::level::info, spdlog::string_view_t(message));
}

void Check(std::error_code ec) {
  if (ec) {
    throw std::system_error(ec);
  }
}

std::array<Sample, 2> RunReplica() {
  quorumkit::raft::test::Disk disk;
  std::error_code ec;
  auto driver = quorumkit::raft::Driver::Open(
      {.group_id = "demo", .local_peer = "a", .initial_voters = {.peers = {"a"}, .old_peers = {}}}, {},
      std::make_unique<quorumkit::raft::test::MemoryStorage>(disk), {}, 0,
      [](uint64_t, quorumkit::raft::LogEntry) { return std::error_code{}; }, ec);
  Check(ec);

  quorumkit::raft::ReplicaView view;
  Check(driver->GetView(view));
  const auto follower = Capture(view);

  Check(driver->Tick(driver->NextDeadline().value()));
  Check(driver->GetView(view));
  if (view.role != Role::kLeader) {
    throw std::runtime_error("The single voter did not become leader");
  }

  return {follower, Capture(view)};
}

bool Publish(const std::array<Sample, 2>& samples, std::ostream& metrics, std::ostream& spans) {
  auto latest = samples.back();

  // Set the timer well past the end of this run. Force a collection after the election.
  otel::sdk::metrics::PeriodicExportingMetricReaderOptions options;
  options.export_interval_millis = 1h;
  options.export_timeout_millis = 2s;

  // The gauge values outlive the meter provider and its reader.
  otel::sdk::metrics::MeterProvider meters;
  meters.AddMetricReader(std::make_shared<otel::sdk::metrics::PeriodicExportingMetricReader>(
      otel::exporter::metrics::OStreamMetricExporterFactory::Create(metrics), options));

  otel::sdk::trace::TracerProvider traces(std::make_unique<otel::sdk::trace::SimpleSpanProcessor>(
      otel::exporter::trace::OStreamSpanExporterFactory::Create(spans)));
  const auto meter = meters.GetMeter("quorumkit");
  const auto tracer = traces.GetTracer("quorumkit");
  const auto logger = spdlog::stderr_logger_mt("quorumkit");

  const auto gauges = Observe(*meter, latest);
  const auto errors =
      meter->CreateInt64ObservableGauge("ExampleApplication.QuorumKit.RaftPeersWithErrors", "", "{peer}");
  errors->AddCallback(ObserveValue, &latest.peers_with_errors);

  for (const auto& sample : samples) {
    ReportRole(sample, *tracer, *logger);
  }

  return meters.ForceFlush(5s);
}

bool Export(const std::array<Sample, 2>& samples) {
  std::ostringstream metrics;
  std::ostringstream spans;
  const bool flushed = Publish(samples, metrics, spans);
  const auto measurements = metrics.str();
  const auto observations = spans.str();
  std::cout << measurements << observations;

  for (const auto* name : {"RaftTerm", "RaftApplyLag", "RaftPeersWithErrors", "RaftSnapshotIndex", "RaftIsLeader"}) {
    const auto expected = std::string(": ExampleApplication.QuorumKit.") + name + "\n";
    if (measurements.find(expected) == std::string::npos) {
      std::cerr << "Missing gauge" << expected;
      return false;
    }
  }

  return flushed && measurements.find("Peer: counter") != std::string::npos &&
         observations.find("quorumkit.replica.role_observed") != std::string::npos &&
         observations.find("raft.role: leader") != std::string::npos;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc == 2) {
      CheckHighIndexes(argv[1]);
      return 0;
    }

    // Hand copies of the view to the telemetry worker. The replica never
    // calls the logger, metrics SDK, or trace exporter.
    const auto samples = RunReplica();
    return std::async(std::launch::async, Export, samples).get() ? 0 : 1;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
