package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.time.Duration;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.quorumkit.registry.Placement.Group;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.Placement.Move;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.registry.Placement.Version;
import org.quorumkit.registry.Placement.Wait;

/// Which groups can leave C? D has room for one new voter. D already votes in inventory.
@NullMarked
class PlacementTest {
  private static final Host A = new Host("a", "west", 0);
  private static final Host B = new Host("b", "north", 0);
  private static final Host C = new Host("c", "east", 1);
  private static final Host D = new Host("d", "east", 1);
  private static final Host E = new Host("e", "north", 1);
  private static final List<Host> HOSTS = List.of(A, B, C, D, E);
  private static final Map<String, String> LEDGER_VOTERS = Map.of("a", "1", "b", "2", "c", "3");
  private static final Group BOOK =
      new Group("ledger", LEDGER_VOTERS, Optional.of(new Version(7, 19)));
  private static final Duration MINUTE = Duration.ofMinutes(1);
  private static final Report LOST = new Report("a", "c", Duration.ZERO, MINUTE);
  private static final Report ALSO_LOST = new Report("b", "c", Duration.ofSeconds(2), MINUTE);

  @Test
  void oneHostAndThreeDifferentAnswers() {
    var stock =
        new Group(
            "inventory", Map.of("b", "1", "c", "2", "d", "3"), Optional.of(new Version(8, 4)));
    var printer = new Group("receipts", Map.of("a", "p", "c", "q", "e", "r"), Optional.empty());
    var placement = new Placement(HOSTS, List.of(BOOK, stock, printer));

    var drain = placement.drain("c");
    assertEquals(
        List.of(
            new Wait(stock, "no spare in a third zone"),
            new Move(BOOK, "c", D),
            new Wait(printer, "no quorum-confirmed membership")),
        drain);
    assertEquals(drain, placement.repair("c", List.of(LOST, ALSO_LOST)));
    assertThrows(UnsupportedOperationException.class, drain::clear);
  }

  @Test
  void warningsCannotReplaceAHealthyVoter() {
    var placement = new Placement(HOSTS, List.of(BOOK));
    var seen = new Report("e", "c", Duration.ZERO, Duration.ZERO);
    var stale = new Report("b", "c", Duration.ofSeconds(11), MINUTE);
    var recent = new Report("b", "c", Duration.ZERO, MINUTE.minusNanos(1));
    var other = new Report("b", "e", Duration.ZERO, MINUTE);
    var stranger = new Report("unknown", "c", Duration.ZERO, MINUTE);
    var self = new Report("c", "c", Duration.ZERO, MINUTE);

    for (var reports :
        List.of(
            List.of(LOST),
            List.of(LOST, LOST),
            List.of(LOST, stale),
            List.of(LOST, recent),
            List.of(LOST, ALSO_LOST, recent),
            List.of(LOST, other),
            List.of(LOST, stranger),
            List.of(LOST, self),
            List.of(LOST, ALSO_LOST, seen))) {
      assertInstanceOf(Wait.class, placement.repair("c", reports).getFirst());
      assertEquals(placement.repair("c", reports), placement.repair("c", reports.reversed()));
    }

    var lastProbe = new Report("b", "c", Duration.ofSeconds(10), MINUTE);
    assertEquals(placement.drain("c"), placement.repair("c", List.of(LOST, lastProbe)));

    var oldReply = new Report("e", "c", Duration.ofSeconds(11), Duration.ZERO);
    assertEquals(List.of(new Move(BOOK, "c", D)), placement.drain("c"));
    assertEquals(placement.drain("c"), placement.repair("c", List.of(LOST, ALSO_LOST, oldReply)));
  }

  @Test
  void shareCapacityInNameOrderWithoutSpendingItTwice() {
    var f = new Host("f", "east", 1);
    var hosts = List.of(A, B, C, D, E, f);
    var forms = new Group("forms", LEDGER_VOTERS, BOOK.confirmed());
    var visits = new Group("visits", LEDGER_VOTERS, BOOK.confirmed());
    var groups = List.of(BOOK, visits, forms);
    var placement = new Placement(hosts, groups);

    var plan = placement.drain("c");
    assertEquals(
        List.of(
            new Move(forms, "c", D),
            new Move(BOOK, "c", f),
            new Wait(visits, "no spare in a third zone")),
        plan);
    assertEquals(plan, new Placement(hosts.reversed(), groups.reversed()).drain("c"));
    assertEquals(plan, placement.drain("c"));

    var down = new Report("a", "d", Duration.ZERO, Duration.ofSeconds(1));
    var repair = placement.repair("c", List.of(LOST, ALSO_LOST, down));
    assertEquals(new Move(forms, "c", f), repair.getFirst());
    assertInstanceOf(Wait.class, repair.get(1));
  }

  @Test
  void waitForTheOtherVotersAndForAnyEarlierMove() {
    var fourth =
        new Group("inventory", Map.of("a", "1", "b", "2", "c", "3", "e", "4"), BOOK.confirmed());
    var planner = new Placement(HOSTS, List.of(BOOK, fourth));
    var lostB = new Report("a", "b", Duration.ZERO, Duration.ofSeconds(1));

    assertEquals(
        List.of(
            new Wait(fourth, "expected three voters"),
            new Wait(BOOK, "another voter missed a probe")),
        planner.repair("c", List.of(LOST, ALSO_LOST, lostB)));
  }

  @Test
  void noRoomForThreeZones() {
    var west = new Host("w", "west", 5);
    var planner = new Placement(List.of(A, B, C, west), List.of(BOOK));
    assertInstanceOf(Wait.class, planner.drain("c").getFirst());

    var shared = new Group("other", Map.of("a", "x", "c", "y", "w", "z"), BOOK.confirmed());
    var twoWest = new Placement(List.of(A, B, C, D, west), List.of(shared));
    assertInstanceOf(Wait.class, twoWest.drain("c").getFirst());
  }

  @Test
  void keepTheExactVotersTermAndIndexThatLedToTheMove() {
    var voters = new HashMap<>(LEDGER_VOTERS);
    var hosts = new ArrayList<>(HOSTS);
    var groups = new ArrayList<>(List.of(new Group("ledger", voters, BOOK.confirmed())));
    var planner = new Placement(hosts, groups);

    voters.clear();
    hosts.clear();
    groups.clear();

    var move = assertInstanceOf(Move.class, planner.drain("c").getFirst());
    assertEquals(BOOK, move.group());
    assertThrows(UnsupportedOperationException.class, move.group().voters()::clear);
  }

  @Test
  void rejectAmbiguousNamesAndDeferMissingHosts() {
    assertThrows(IllegalArgumentException.class, () -> new Placement(List.of(A, A), List.of(BOOK)));
    assertThrows(IllegalArgumentException.class, () -> new Placement(HOSTS, List.of(BOOK, BOOK)));
    assertThrows(
        IllegalArgumentException.class,
        () -> new Group("ledger", Map.of("a", "1", "b", "1", "c", "3"), BOOK.confirmed()));
    assertThrows(IllegalArgumentException.class, () -> new Host("a", "west", -1));
    assertThrows(IllegalArgumentException.class, () -> new Version(0, 0));
    assertThrows(IllegalArgumentException.class, () -> new Version(1, -1));
    assertThrows(
        IllegalArgumentException.class, () -> new Report("a", "c", MINUTE.negated(), MINUTE));

    var missing = new Placement(List.of(A, C, D), List.of(BOOK));
    assertInstanceOf(Wait.class, missing.drain("c").getFirst());
    assertThrows(IllegalArgumentException.class, () -> missing.drain("x"));
    assertEquals(List.of(), missing.drain("d"));
  }

  @Test
  void tradeOneVoterInEachOfTenThousandGroups() {
    var groups = PlacementCost.groups();
    assertEquals(10_000, groups.size());

    var spare = new Host("d", "east", groups.size());
    var planner = new Placement(List.of(A, B, C, spare), groups);
    var plan = planner.drain("c");
    assertEquals(groups.size(), plan.size());

    var byName = new HashMap<String, Group>();
    for (var group : groups) {
      byName.put(group.name(), group);
    }

    for (var advice : plan) {
      var move = assertInstanceOf(Move.class, advice);
      assertEquals("c", move.remove());
      assertEquals(spare, move.add());
      assertEquals(byName.remove(move.group().name()), move.group());
    }

    assertEquals(0, byName.size());
  }
}
