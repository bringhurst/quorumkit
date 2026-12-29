package org.quorumkit.registry;

import java.time.Duration;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.registry.Placement.Group;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.Placement.Move;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.registry.Placement.Version;

/// How long does it take to find a spare for each of C's 10,000 voters? Start each run with the
/// same saved records. Include sorting and placement. Check every move after stopping the clock.
@NullMarked
final class PlacementCost {
  private PlacementCost() {}

  static List<Group> groups() {
    var groups = new ArrayList<Group>();
    var voters = Map.of("a", "1", "b", "2", "c", "3");

    for (int i = 0; i < 10_000; i++) {
      groups.add(new Group("orders-" + i, voters, Optional.of(new Version(i + 1, i))));
    }

    return List.copyOf(groups);
  }

  @SuppressWarnings("SystemOut") // The command prints one timing result for the operator.
  public static void main(String[] args) {
    var groups = groups();
    var spare = new Host("d", "east", groups.size());
    var hosts =
        List.of(
            new Host("a", "west", 0), new Host("b", "north", 0), new Host("c", "east", 0), spare);

    var minute = Duration.ofMinutes(1);
    var reports =
        List.of(
            new Report("a", "c", Duration.ZERO, minute),
            new Report("b", "c", Duration.ZERO, minute));

    long[] times = new long[31];
    for (int i = -10; i < times.length; i++) {
      long start = System.nanoTime();
      var plan = new Placement(hosts, groups).repair("c", reports);
      long elapsed = System.nanoTime() - start;

      if (plan.size() != groups.size()
          || plan.stream().anyMatch(step -> !step.equals(new Move(step.group(), "c", spare)))) {
        throw new IllegalStateException("Expected one move to D for every group");
      }

      if (i >= 0) {
        times[i] = elapsed;
      }
    }

    Arrays.sort(times);
    IO.println(groups.size() + " groups, median ns per plan: " + times[times.length / 2]);
  }
}
