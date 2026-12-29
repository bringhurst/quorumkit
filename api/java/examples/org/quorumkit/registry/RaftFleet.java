package org.quorumkit.registry;

import java.time.Duration;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.Set;
import java.util.function.LongSupplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.raft.Membership;
import org.quorumkit.raft.RejectedException;
import org.quorumkit.raft.Replica;
import org.quorumkit.raft.RequestTimeoutException;
import org.quorumkit.registry.Placement.Advice;
import org.quorumkit.registry.Placement.Group;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.Placement.Move;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.registry.Placement.Version;
import org.quorumkit.registry.Placement.Wait;

/// Can C leave the shop? Ask each group that runs there. Give the printers a share of the time even
/// if the order book has lost its leader. Save each group's answer with its proposed move.
@NullMarked
public final class RaftFleet {
  /// Borrow the replica that looks like the leader. Only its quorum read can confirm the voters.
  @FunctionalInterface
  public interface FindLeader {
    Replica<?, ?, ?> find(Duration time) throws InterruptedException;
  }

  /// The operator maps hosts to peer IDs and knows how to reach this group.
  public record Route(Group enrolled, FindLeader leader) {
    public Route(String group, Map<String, String> voters, FindLeader leader) {
      this(new Group(group, voters, Optional.empty()), leader);
    }

    public Route {
      if (enrolled.confirmed().isPresent()) {
        throw new IllegalArgumentException("Read the term and index from the leader");
      }
    }
  }

  /// A planned shutdown and a suspected failure need different evidence.
  public enum Purpose {
    DRAIN,
    REPAIR
  }

  /// Keep the whole read, including both sides of a joint change or a learner still catching up.
  public record Step(Advice advice, Optional<Membership> membership) {
    public Step {
      if (advice instanceof Move move) {
        var saved = membership.flatMap(view -> confirm(move.group(), view));
        if (saved.isEmpty() || !saved.equals(move.group().confirmed())) {
          throw new IllegalArgumentException("Move needs its original voter list");
        }
      }
    }
  }

  /// Give each plan a fresh name. A group name picks one step within that plan.
  public record Plan(
      String id,
      String host,
      Purpose purpose,
      List<Host> hosts,
      List<Report> reports,
      List<Step> steps) {
    @SuppressWarnings("Var") // Copy the inputs before assigning the record fields.
    public Plan {
      if (id.isBlank()) {
        throw new IllegalArgumentException("Name the plan");
      }

      hosts = List.copyOf(hosts);
      reports = List.copyOf(reports);
      steps = List.copyOf(steps);

      if (steps.stream().map(step -> step.advice().group().name()).distinct().count()
          != steps.size()) {
        throw new IllegalArgumentException("Choose one step per group");
      }
    }

    /// Approve just this move. The operator chooses a fresh peer ID on the proposed host.
    public Approval approve(String group, String learner, int losses) {
      return new Approval(this, forGroup(group), learner, losses);
    }

    public List<String> explain() {
      return steps.stream().map(step -> step.advice().explain()).toList();
    }

    // A plan name alone cannot distinguish the observations behind two approvals.
    Map<String, Approval> selected(List<Approval> approvals) {
      var selected = new HashMap<String, Approval>();
      for (var approval : approvals) {
        if (!equals(approval.plan()) || selected.put(approval.group(), approval) != null) {
          throw new IllegalArgumentException("Choose each group once from this plan");
        }
      }

      return Map.copyOf(selected);
    }

    public Step forGroup(String group) {
      return steps.stream()
          .filter(step -> step.advice().group().name().equals(group))
          .findFirst()
          .orElseThrow(() -> new IllegalArgumentException("No plan for " + group));
    }
  }

  /// Replay an incident or plan maintenance with the same readings. Neither call contacts a peer.
  public static final class Survey {
    private final String host;
    private final List<Host> hosts;
    private final Map<String, Membership> views;
    private final Placement placement;

    private Survey(
        String host, List<Host> hosts, List<Group> groups, Map<String, Membership> views) {
      this.host = host;
      this.hosts = List.copyOf(hosts);
      this.views = Map.copyOf(views);
      placement = new Placement(hosts, groups);
    }

    public Plan drain(String id) {
      return plan(id, Purpose.DRAIN, List.of(), placement.drain(host));
    }

    public Plan repair(String id, List<Report> reports) {
      var snapshot = List.copyOf(reports);
      return plan(id, Purpose.REPAIR, snapshot, placement.repair(host, snapshot));
    }

    private Plan plan(String id, Purpose purpose, List<Report> reports, List<Advice> advice) {
      return new Plan(id, host, purpose, hosts, reports, advice.stream().map(this::step).toList());
    }

    private Step step(Advice advice) {
      var group = advice.group();
      var view = Optional.ofNullable(views.get(group.name()));
      if (view.isPresent() && group.confirmed().isEmpty()) {
        var reason =
            view.get().stable() ? "voters differ from inventory" : "voter change in progress";
        return new Step(new Wait(group, reason), view);
      }

      return new Step(advice, view);
    }
  }

  private final List<Host> hosts;
  private final List<Route> routes;
  private final LongSupplier millis;

  /// Use one monotonic clock for all the groups, including leader discovery.
  public RaftFleet(List<Host> hosts, List<Route> routes, LongSupplier millis) {
    this.hosts = List.copyOf(hosts);
    this.routes =
        routes.stream().sorted(Comparator.comparing(route -> route.enrolled().name())).toList();
    this.millis = millis;

    if (this.hosts.stream().map(Host::name).distinct().count() != this.hosts.size()
        || this.routes.stream().map(route -> route.enrolled().name()).distinct().count()
            != this.routes.size()) {
      throw new IllegalArgumentException("Duplicate host or group");
    }
  }

  /// Divide the remaining time among the groups still waiting. A quick answer leaves more time for
  /// the next group. A missing leader leaves that group's move on hold.
  public Survey inspect(String host, Duration timeout) throws InterruptedException {
    if (hosts.stream().noneMatch(machine -> machine.name().equals(host))) {
      throw new IllegalArgumentException("Choose a known host");
    }

    long end = deadline(timeout);
    var local =
        routes.stream().filter(route -> route.enrolled().voters().containsKey(host)).toList();
    var groups = new ArrayList<Group>();
    var views = new HashMap<String, Membership>();

    for (int i = 0; i < local.size(); i++) {
      var route = local.get(i);
      var group = route.enrolled();
      var view = read(route, share(end, local.size() - i));
      view.ifPresent(answer -> views.put(group.name(), answer));

      var confirmed = view.flatMap(answer -> confirm(group, answer));
      groups.add(new Group(group.name(), group.voters(), confirmed));
    }

    return new Survey(host, hosts, groups, views);
  }

  List<Host> hosts() {
    return hosts;
  }

  Optional<Route> route(Group group) {
    return routes.stream()
        .filter(route -> route.enrolled().name().equals(group.name()))
        .filter(route -> route.enrolled().voters().equals(group.voters()))
        .findFirst();
  }

  Optional<Membership> read(Route route, long end) throws InterruptedException {
    try {
      var replica = route.leader().find(remaining(end));
      if (!route.enrolled().name().equals(replica.group())) {
        return Optional.empty();
      }

      var leader = replica.requireLeadership();
      return Optional.of(leader.readMembership(remaining(end)));
    } catch (RequestTimeoutException | RejectedException unavailable) {
      return Optional.empty();
    }
  }

  long deadline(Duration timeout) {
    if (timeout.toMillis() < 1) {
      throw new IllegalArgumentException("Allow at least one millisecond");
    }

    return Math.addExact(millis.getAsLong(), timeout.toMillis());
  }

  // Keep the original deadline even if a host callback runs past it.
  long share(long end, int waiting) {
    long now = millis.getAsLong();
    return now >= end ? end : now + (end - now) / waiting;
  }

  Duration remaining(long end) throws InterruptedException {
    if (Thread.currentThread().isInterrupted()) {
      throw new InterruptedException("Stopped checking the voter lists");
    }

    long left = end - millis.getAsLong();
    if (left <= 0) {
      throw new RequestTimeoutException();
    }

    return Duration.ofMillis(left);
  }

  static Optional<Version> confirm(Group group, Membership view) {
    if (!view.stable()
        || !group.name().equals(view.group())
        || !Set.copyOf(group.voters().values()).equals(Set.copyOf(view.voters()))) {
      return Optional.empty();
    }

    return Optional.of(new Version(view.term(), view.configurationIndex()));
  }
}
