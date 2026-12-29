package org.quorumkit.registry;

import java.time.Duration;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.swim.Report.Health;
import org.quorumkit.swim.Step;

/// A misses C and tells B. How many witnesses does the shop have? Count only A until B runs its own
/// probe. A reply ends that observer's run of misses. A new incarnation ends every run for C. See
/// SWIM §§3.1 and 4.2.
///
/// Run the detectors on one thread with one clock in milliseconds, starting at zero. The launcher
/// assigns one fresh node ID per host. Start a new log when the roster changes.
@NullMarked
public final class ProbeLog {
  private record Reading(long since, long at) {
    boolean missed() {
      return since < at;
    }

    Reading then(Reading next) {
      if (missed() && next.missed() && next.at - at <= Placement.MAX_AGE.toMillis()) {
        return new Reading(since, next.at);
      }

      return next;
    }

    Report report(String observer, String host, long now) {
      return new Report(observer, host, Duration.ofMillis(now - at), Duration.ofMillis(at - since));
    }
  }

  private static final class Subject {
    final String host;
    final Map<String, Reading> readings = new HashMap<>();
    long incarnation;

    Subject(String host) {
      this.host = host;
    }

    void answer(Subject observer, long at) {
      readings.put(observer.host, new Reading(at, at));
    }

    // A can still be probing C at incarnation seven when B hears C refute it at eight.
    void advance(long seen) {
      if (Long.compareUnsigned(seen, incarnation) > 0) {
        readings.clear();
        incarnation = seen;
      }
    }
  }

  private final Map<Long, Subject> nodes = new HashMap<>();

  public ProbeLog(Map<Long, String> hosts) {
    var names = new HashSet<String>();
    for (var entry : Map.copyOf(hosts).entrySet()) {
      var host = entry.getValue();
      if (host.isBlank() || !names.add(host)) {
        throw new IllegalArgumentException("Choose one node per host");
      }

      nodes.put(entry.getKey(), new Subject(host));
    }
  }

  /// Pass each local step once in delivery order. The starting rows all say alive at zero.
  public void observe(Step step) {
    for (var view : step.changes()) {
      var news = view.report();
      var observer = nodes.get(view.observer());
      var subject = nodes.get(news.subject());
      if (observer == null || subject == null || news.incarnation() == 0) {
        continue;
      }

      subject.advance(news.incarnation());
      if (news.state() == Health.ALIVE && news.incarnation() == subject.incarnation) {
        subject.answer(observer, view.observedAt());
      }
    }

    step.result().ifPresent(this::finished);
  }

  private void finished(Step.Result result) {
    var observer = nodes.get(result.observer());
    var subject = nodes.get(result.subject());
    if (observer == null || subject == null) {
      return;
    }

    if (result.outcome() != Step.Outcome.MISSED) {
      subject.answer(observer, result.observedAt());
      return;
    }

    // Charge a late wakeup to the age of the miss. The probe ended at its deadline.
    if (result.incarnation() == subject.incarnation) {
      var miss = new Reading(result.started(), result.deadline());
      subject.readings.merge(observer.host, miss, Reading::then);
    }
  }

  /// Take one reading per directed link. A saved plan keeps the ages it saw at the time.
  public List<Report> snapshot(long now) {
    var reports = new ArrayList<Report>();
    for (var subject : nodes.values()) {
      subject.readings.forEach(
          (observer, reading) -> reports.add(reading.report(observer, subject.host, now)));
    }

    reports.sort(Comparator.comparing(Report::observer).thenComparing(Report::host));
    return List.copyOf(reports);
  }
}
