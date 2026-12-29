package org.quorumkit.registry;

import java.time.Duration;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.OptionalLong;
import java.util.function.LongSupplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.coordination.Members;
import org.quorumkit.coordination.Version;
import org.quorumkit.coordination.Versioned;
import org.quorumkit.swim.Report.Health;
import org.quorumkit.swim.Step;

/// Two printers list the same address. Which one did A miss? Pair the version from each
/// registration with its node ID. The new printer gets its own ticket and node ID. See SWIM §4.2.
///
/// Use versions from one coordination group. Rebuild the display when assignments change. Only the
/// sessions own the tickets.
@NullMarked
public final class PrinterDirectory {
  /// Date each warning on the observer's clock so the display can discard stale reports.
  public record Warning(Step.View view, Duration age) {}

  /// A registered printer can appear before the shop assigns its node ID.
  public record Entry(Versioned<String> printer, OptionalLong node, Optional<Warning> warning) {}

  private final Members<String> printers;
  private final long observer;
  private final Map<Version, Long> nodes;
  private final Map<Long, Step.View> rows = new HashMap<>();

  public PrinterDirectory(Members<String> printers, long observer, Map<Version, Long> nodes) {
    this.printers = printers;
    this.observer = observer;
    this.nodes = Map.copyOf(nodes);
  }

  /// Pass the detector's starting rows and each change in delivery order on the same thread.
  public void observe(Step.View view) {
    if (view.observer() == observer) {
      rows.put(view.report().subject(), view);
    }
  }

  /// A printer can leave between the list and the read. Date the warnings after the last read,
  /// using the observer's clock in milliseconds.
  public List<Entry> list(LongSupplier clock) throws InterruptedException {
    var found = new ArrayList<Versioned<String>>();
    for (var printer : printers.list()) {
      printer.readIfPresent().ifPresent(found::add);
    }

    long now = clock.getAsLong();
    return found.stream().map(printer -> describe(printer, now)).toList();
  }

  private Entry describe(Versioned<String> printer, long now) {
    var node = nodes.get(printer.version());
    if (node == null) {
      return new Entry(printer, OptionalLong.empty(), Optional.empty());
    }

    return new Entry(printer, OptionalLong.of(node), warning(node, now));
  }

  private Optional<Warning> warning(long node, long now) {
    var view = rows.get(node);
    if (view == null || view.report().state() == Health.ALIVE) {
      return Optional.empty();
    }

    long age = now - view.observedAt();
    if (Long.compareUnsigned(now, view.observedAt()) < 0
        || Long.compareUnsigned(age, Placement.MAX_AGE.toMillis()) > 0) {
      return Optional.empty();
    }

    return Optional.of(new Warning(view, Duration.ofMillis(age)));
  }
}
