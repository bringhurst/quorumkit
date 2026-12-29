#pragma once

#include <opentelemetry/sdk/metrics/metric_reader.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace registry {

// Can Java and C++ plot the same measurements? Sort the points by name
// and labels. Print the value for a gauge, the total for a counter and
// the count and sum for a histogram. Compare with the prediction for this run.
namespace sdk = opentelemetry::sdk::metrics;

class Reader final : public sdk::MetricReader {
 public:
  sdk::AggregationTemporality GetAggregationTemporality(sdk::InstrumentType type) const noexcept override {
    // A cumulative reader can repeat the last point after the peer has gone.
    // A gauge needs just the values observed during this collection.
    if (type == sdk::InstrumentType::kObservableGauge) {
      return sdk::AggregationTemporality::kDelta;
    }

    return sdk::AggregationTemporality::kCumulative;
  }

  std::string CollectRows() {
    sdk::ResourceMetrics samples;
    if (!Collect([&](sdk::ResourceMetrics& batch) {
          samples = std::move(batch);
          return true;
        })) {
      throw std::runtime_error("Collection failed");
    }

    std::vector<std::string> rows;
    for (const auto& scope : samples.scope_metric_data_) {
      for (const auto& metric : scope.metric_data_) {
        if (metric.aggregation_temporality != GetAggregationTemporality(metric.instrument_descriptor.type_)) {
          throw std::runtime_error("Unexpected collection interval");
        }

        for (const auto& point : metric.point_data_attr_) {
          rows.push_back(Row(metric.instrument_descriptor, point));
        }
      }
    }

    std::ranges::sort(rows);
    std::string result;
    for (const auto& row : rows) {
      result += row + '\n';
    }
    return result;
  }

  void Check(const char* path) { Check(path, CollectRows()); }

  static void Check(const char* path, const std::string& actual) {
    std::ifstream file(path);
    if (!file) {
      throw std::runtime_error("Missing predictions");
    }
    const std::string expected(std::istreambuf_iterator<char>{file}, {});

    std::cout << actual;
    if (actual != expected) {
      throw std::runtime_error("Unexpected measurements");
    }
  }

 private:
  static std::string Row(const sdk::InstrumentDescriptor& instrument, const sdk::PointDataAttributes& point) {
    std::ostringstream out;
    out << instrument.name_ << ' ' << instrument.unit_;
    for (const auto& [key, value] : point.attributes) {
      out << ' ' << key << '=' << opentelemetry::nostd::get<std::string>(value);
    }

    if (instrument.type_ == sdk::InstrumentType::kObservableGauge) {
      const auto& gauge = opentelemetry::nostd::get<sdk::LastValuePointData>(point.point_data);
      if (!gauge.is_lastvalue_valid_) {
        throw std::runtime_error("Missing gauge value");
      }
      out << ' ' << opentelemetry::nostd::get<int64_t>(gauge.value_);
    } else if (instrument.type_ == sdk::InstrumentType::kCounter) {
      const auto& sum = opentelemetry::nostd::get<sdk::SumPointData>(point.point_data);
      if (!sum.is_monotonic_) {
        throw std::runtime_error("Expected a monotonic counter");
      }
      out << ' ' << opentelemetry::nostd::get<int64_t>(sum.value_);
    } else if (instrument.type_ == sdk::InstrumentType::kHistogram) {
      const auto& histogram = opentelemetry::nostd::get<sdk::HistogramPointData>(point.point_data);
      out << ' ' << histogram.count_ << ' ' << std::setprecision(std::numeric_limits<double>::max_digits10)
          << opentelemetry::nostd::get<double>(histogram.sum_);
    } else {
      throw std::runtime_error("Unexpected instrument");
    }
    return out.str();
  }

  bool OnForceFlush(std::chrono::microseconds) noexcept override { return true; }
  bool OnShutDown(std::chrono::microseconds) noexcept override { return true; }
};

}  // namespace registry
