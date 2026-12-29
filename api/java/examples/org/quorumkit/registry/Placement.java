package org.quorumkit.registry;

import java.time.Duration;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.Set;
import java.util.TreeMap;
import org.jspecify.annotations.NullMarked;

/// Can one disk take all three voters off the ferry? Try each group against the same list. The
/// planner wants three voters in three zones. Only Raft can change a voter list. See Ongaro's
/// dissertation, section 4.2.1, on catching up the new server.
@NullMarked
public final class Placement {
  static final Duration MAX_AGE = Duration.ofSeconds(10);
  private static final Duration GRACE = Duration.ofMinutes(1);

  /// An authorized machine. Each free slot has room for one more group's learner and disk.
  public record Host(String name, String zone, int free) {
    public Host {
      if (name.isBlank() || zone.isBlank() || free < 0) {
        throw new IllegalArgumentException("Expected a host, zone and free slot count");
      }
    }
  }

  /// A saved quorum read of stable membership. Omit this stamp for a local view or a change in
  /// flight.
  public record Version(long term, long configurationIndex) {
    public Version {
      if (term <= 0 || configurationIndex < 0) {
        throw new IllegalArgumentException("Expected a leader term and configuration index");
      }
    }
  }

  /// Map each host to the ID of its voter in this group. Keep the map and stamp together.
  public record Group(String name, Map<String, String> voters, Optional<Version> confirmed) {
    @SuppressWarnings("Var") // Copy the voter map before assigning the field.
    public Group {
      voters = Map.copyOf(voters);
      if (name.isBlank()
          || voters.keySet().stream().anyMatch(String::isBlank)
          || voters.values().stream().anyMatch(String::isBlank)
          || new HashSet<>(voters.values()).size() != voters.size()) {
        throw new IllegalArgumentException("Expected a group and distinct voter IDs");
      }
    }
  }

  /// Age is the time since the last reading. Silence covers a run of missed probes through the last
  /// deadline. Use zero for an answer or a refutation.
  public record Report(String observer, String host, Duration age, Duration silence) {
    public Report {
      if (age.isNegative() || silence.isNegative()) {
        throw new IllegalArgumentException("Negative probe time");
      }
    }
  }

  /// One suggestion per group. The operator decides which moves to approve.
  public sealed interface Advice permits Move, Wait {
    Group group();

    String explain();
  }

  /// Add the replacement before removing the old voter.
  public record Move(Group group, String remove, Host add) implements Advice {
    @Override
    public String explain() {
      return group.name() + ": add " + add.name() + " in " + add.zone() + ", then remove " + remove;
    }
  }

  /// Leave the voter list alone and tell the operator which check failed.
  public record Wait(Group group, String reason) implements Advice {
    @Override
    public String explain() {
      return group.name() + ": wait, " + reason;
    }
  }

  private final Map<String, Host> inventory = new TreeMap<>();
  private final List<Group> groups;

  public Placement(List<Host> hosts, List<Group> groups) {
    for (var host : hosts) {
      if (inventory.put(host.name(), host) != null) {
        throw new IllegalArgumentException("Duplicate host");
      }
    }

    if (groups.stream().map(Group::name).distinct().count() != groups.size()) {
      throw new IllegalArgumentException("Duplicate group");
    }

    this.groups = groups.stream().sorted(Comparator.comparing(Group::name)).toList();
  }

  /// The operator wants this machine offline for maintenance.
  public List<Advice> drain(String host) {
    return plan(host, /* eligible= */ true, Set.of());
  }

  /// Require two observers to report a full minute of silence. A fresh reply or a shorter outage
  /// leaves the host in place. A single recent failure takes a spare out of consideration.
  public List<Advice> repair(String host, List<Report> reports) {
    var witnesses = new HashSet<String>();
    var avoid = new HashSet<String>();

    for (var report : reports) {
      if (!inventory.containsKey(report.observer())
          || report.observer().equals(report.host())
          || report.age().compareTo(MAX_AGE) > 0) {
        continue;
      }

      if (report.silence().isPositive()) {
        avoid.add(report.host());
      }

      if (report.host().equals(host)) {
        if (report.silence().compareTo(GRACE) < 0) {
          return plan(host, /* eligible= */ false, Set.of());
        }

        witnesses.add(report.observer());
      }
    }

    return plan(host, witnesses.size() >= 2, avoid);
  }

  // Spend each spare slot once per plan. Break ties by group name, then host name.
  private List<Advice> plan(String host, boolean eligible, Set<String> avoid) {
    if (!inventory.containsKey(host)) {
      throw new IllegalArgumentException("Unknown host");
    }

    var used = new HashMap<String, Integer>();
    var result = new ArrayList<Advice>();
    for (var group : groups) {
      if (!group.voters().containsKey(host)) {
        continue;
      }

      if (group.confirmed().isEmpty()) {
        result.add(new Wait(group, "no quorum-confirmed membership"));
      } else if (!eligible) {
        result.add(new Wait(group, "check the probe reports"));
      } else {
        result.add(replace(group, host, avoid, used));
      }
    }

    return List.copyOf(result);
  }

  private Advice replace(Group group, String host, Set<String> avoid, Map<String, Integer> used) {
    if (group.voters().size() != 3) {
      return new Wait(group, "expected three voters");
    }

    // With C down, A, B and D would all have to cooperate in the four-voter group.
    var remaining = new HashSet<>(group.voters().keySet());
    remaining.remove(host);
    if (remaining.stream().anyMatch(avoid::contains)) {
      return new Wait(group, "another voter missed a probe");
    }

    var zones = new HashSet<String>();
    for (var name : remaining) {
      var voter = inventory.get(name);
      if (voter == null) {
        return new Wait(group, "missing host in inventory");
      }

      zones.add(voter.zone());
    }

    if (zones.size() != 2) {
      return new Wait(group, "both remaining voters share a zone");
    }

    for (var candidate : inventory.values()) {
      var name = candidate.name();
      if (group.voters().containsKey(name)
          || avoid.contains(name)
          || zones.contains(candidate.zone())
          || used.getOrDefault(name, 0) >= candidate.free()) {
        continue;
      }

      used.merge(name, 1, Integer::sum);
      return new Move(group, host, candidate);
    }

    return new Wait(group, "no spare in a third zone");
  }
}
