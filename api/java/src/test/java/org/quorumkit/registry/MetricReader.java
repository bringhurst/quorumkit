package org.quorumkit.registry;

import static java.nio.charset.StandardCharsets.UTF_8;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import io.opentelemetry.api.common.AttributeType;
import io.opentelemetry.api.common.Attributes;
import io.opentelemetry.sdk.metrics.data.AggregationTemporality;
import io.opentelemetry.sdk.metrics.data.MetricData;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Collection;
import java.util.Comparator;
import org.jspecify.annotations.NullMarked;

/// Do the Java and C++ readers agree? Compare the actual instruments, units and sorted labels with
/// the same rows as the C++ reader. Each histogram has a count and a sum in seconds.
@NullMarked
final class MetricReader {
  private MetricReader() {}

  static void check(Collection<MetricData> metrics, String prediction) throws IOException {
    var rows = new ArrayList<String>();
    for (var metric : metrics) {
      switch (metric.getType()) {
        case LONG_GAUGE -> {
          for (var point : metric.getLongGaugeData().getPoints()) {
            rows.add(labels(metric, point.getAttributes()) + " " + point.getValue());
          }
        }
        case LONG_SUM -> {
          var sum = metric.getLongSumData();
          assertTrue(sum.isMonotonic());
          assertEquals(AggregationTemporality.CUMULATIVE, sum.getAggregationTemporality());
          for (var point : sum.getPoints()) {
            rows.add(labels(metric, point.getAttributes()) + " " + point.getValue());
          }
        }
        case HISTOGRAM -> {
          var histogram = metric.getHistogramData();
          assertEquals(AggregationTemporality.CUMULATIVE, histogram.getAggregationTemporality());
          for (var point : histogram.getPoints()) {
            rows.add(
                labels(metric, point.getAttributes())
                    + " "
                    + point.getCount()
                    + " "
                    + point.getSum());
          }
        }
        default -> throw new AssertionError(metric.getType());
      }
    }

    rows.sort(Comparator.naturalOrder());
    try (var file = MetricReader.class.getResourceAsStream(prediction)) {
      if (file == null) {
        throw new IOException("Missing " + prediction);
      }

      assertEquals(new String(file.readAllBytes(), UTF_8), String.join("\n", rows) + "\n");
    }
  }

  private static String labels(MetricData metric, Attributes attributes) {
    var labels = new ArrayList<String>();
    attributes.forEach((key, value) -> {
      assertEquals(AttributeType.STRING, key.getType());
      labels.add(key.getKey() + "=" + value);
    });

    labels.sort(Comparator.naturalOrder());
    return metric.getName() + " " + metric.getUnit() + " " + String.join(" ", labels);
  }
}
