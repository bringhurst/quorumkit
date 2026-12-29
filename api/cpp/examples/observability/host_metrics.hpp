#pragma once

#include <opentelemetry/metrics/meter.h>
#include <opentelemetry/metrics/sync_instruments.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <utility>

namespace registry {

// The exporter is stuck. Can B still vote? The driver thread fills one
// small batch with numbers. A full batch costs us the next sample. The
// voter never has to wait for a chart.
class HostSamples {
 public:
  enum class Protocol { kAbd, kPaxos };
  using Clock = std::chrono::steady_clock;

  explicit HostSamples(Protocol protocol) : protocol_(protocol) {}

  void Packet(size_t bytes, bool queued) noexcept { Add({queued ? Kind::kSent : Kind::kDropped, bytes, {}}); }

  // The store owns the bytes. Include all its syncs and pass the
  // original error back to the driver even if the batch is full.
  template <class Write, class Now = decltype(&Clock::now)>
  void Save(size_t bytes, Write write, Now now = Clock::now) {
    const auto start = now();
    try {
      write();
    } catch (...) {
      Add({Kind::kFailed, bytes, now() - start});
      throw;
    }

    Add({Kind::kSaved, bytes, now() - start});
  }

 private:
  friend class HostMetrics;

  enum class Kind { kSent, kDropped, kSaved, kFailed };

  struct Sample {
    Kind kind;
    size_t bytes;
    std::chrono::duration<double> elapsed;
  };

  void Add(Sample sample) noexcept {
    if (size_ < samples_.size()) {
      samples_[size_++] = sample;
    } else if (dropped_ < std::numeric_limits<int64_t>::max()) {
      ++dropped_;
    }
  }

  Protocol protocol_;
  std::array<Sample, 16> samples_{};
  size_t size_ = 0;
  int64_t dropped_ = 0;
};

// Give the reporter a finished batch. Only this thread touches the meter.
class HostMetrics {
 public:
  explicit HostMetrics(opentelemetry::metrics::Meter& meter)
      : packets_(meter.CreateUInt64Counter("ExampleApplication.QuorumKit.PacketsSent", "", "{packet}")),
        sent_(meter.CreateUInt64Counter("ExampleApplication.QuorumKit.PacketBytesSent", "", "By")),
        refused_(meter.CreateUInt64Counter("ExampleApplication.QuorumKit.PacketOffersDropped", "", "{packet}")),
        lost_(meter.CreateUInt64Counter("ExampleApplication.QuorumKit.SamplesDropped", "", "{sample}")),
        saved_(meter.CreateUInt64Counter("ExampleApplication.QuorumKit.SaveBytes", "", "By")),
        duration_(meter.CreateDoubleHistogram("ExampleApplication.QuorumKit.SaveDuration", "", "s")) {}

  void Record(const HostSamples& batch) const {
    using Kind = HostSamples::Kind;
    using Label = std::pair<opentelemetry::nostd::string_view, opentelemetry::common::AttributeValue>;
    const Label protocol{"Protocol", batch.protocol_ == HostSamples::Protocol::kAbd ? "ABD" : "Paxos"};

    for (size_t i = 0; i < batch.size_; ++i) {
      const auto& sample = batch.samples_[i];

      if (sample.kind == Kind::kSent || sample.kind == Kind::kDropped) {
        packets_->Add(1, {protocol});
        sent_->Add(sample.bytes, {protocol});

        if (sample.kind == Kind::kDropped) {
          refused_->Add(1, {protocol});
        }
        continue;
      }

      const std::initializer_list<Label> labels = {protocol,
                                                   {"Outcome", sample.kind == Kind::kSaved ? "Success" : "Failed"}};

      saved_->Add(sample.bytes, labels);
      duration_->Record(sample.elapsed.count(), labels, opentelemetry::context::Context{});
    }

    if (batch.dropped_ != 0) {
      lost_->Add(batch.dropped_, {protocol});
    }
  }

 private:
  using Counter = opentelemetry::nostd::unique_ptr<opentelemetry::metrics::Counter<uint64_t>>;

  Counter packets_;
  Counter sent_;
  Counter refused_;
  Counter lost_;
  Counter saved_;
  opentelemetry::nostd::unique_ptr<opentelemetry::metrics::Histogram<double>> duration_;
};

}  // namespace registry
