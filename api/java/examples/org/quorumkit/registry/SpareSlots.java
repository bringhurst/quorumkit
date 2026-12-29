package org.quorumkit.registry;

import java.time.Duration;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.Set;
import java.util.function.Consumer;
import java.util.function.Supplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.raft.Membership;
import org.quorumkit.raft.RequestTimeoutException;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.registry.RaftFleet.Plan;
import org.quorumkit.registry.RaftFleet.Purpose;

/// Two plans show a free disk on D. Who gets it? The shop keeps one book for the whole maintenance
/// window. Each move claims one slot and one peer ID in its group. Keep the book through retries. A
/// process restart loses these reservations.
@NullMarked
public final class SpareSlots {
  /// The operator authorizes a new peer on one host in one group.
  public record Spare(String group, String host, String peer) {}

  /// Take a fresh snapshot after the leader answers. The names in `available` are hosts.
  public record Conditions(Set<String> available, List<Report> reports) {
    @SuppressWarnings("Var") // Copy both collections before assigning the record fields.
    public Conditions {
      available = Set.copyOf(available);
      reports = List.copyOf(reports);
    }
  }

  /// A reservation either holds a spare for this move or gives a reason to wait.
  public sealed interface Result permits Held, Blocked {}

  /// The read records what the leader saw when we set the disk aside. Keep using the original
  /// approval when asking Raft to admit the change.
  public static final class Held implements Result {
    private final Approval approval;
    private final Membership observed;
    private final Conditions conditions;
    private boolean started;

    private Held(Approval approval, Membership observed, Conditions conditions) {
      this.approval = approval;
      this.observed = observed;
      this.conditions = conditions;
    }

    public Approval approval() {
      return approval;
    }

    public Membership observed() {
      return observed;
    }

    public Conditions conditions() {
      return conditions;
    }

    // A second operator can get the same reservation. Only one can start the move.
    synchronized boolean begin() {
      if (started) {
        return false;
      }

      started = true;
      return true;
    }
  }

  /// The caller must resolve this problem before starting a learner.
  public record Blocked(String reason) implements Result {}

  private final RaftFleet fleet;
  private final Set<Spare> spares;
  private final Map<String, Plan> plans = new HashMap<>();
  private final Map<String, Held> groups = new HashMap<>();
  private final Map<String, Integer> used = new HashMap<>();

  public SpareSlots(RaftFleet fleet, List<Spare> spares) {
    this.fleet = fleet;
    this.spares = Set.copyOf(spares);
  }

  /// Check the operator's inventory before contacting a group. Take a fresh snapshot on every
  /// attempt. A successful retry returns the first reservation, including its readings.
  public Result reserve(Approval approval, Supplier<Conditions> snapshot, Duration timeout)
      throws InterruptedException {
    return reserveUntil(approval, snapshot, ignored -> {}, fleet.deadline(timeout));
  }

  RaftFleet fleet() {
    return fleet;
  }

  Result reserveUntil(
      Approval approval, Supplier<Conditions> snapshot, Consumer<Membership> observe, long end)
      throws InterruptedException {
    var move = approval.move();
    var route = fleet.route(move.group());
    var spare = new Spare(approval.group(), move.add().name(), approval.learner());

    if (route.isEmpty() || !spares.contains(spare) || !fleet.hosts().contains(move.add())) {
      return new Blocked("check the host and peer assignments");
    }

    var answer = fleet.read(route.get(), end);
    if (answer.isEmpty()) {
      return new Blocked("no quorum-confirmed membership");
    }

    var view = answer.get();
    observe.accept(view);
    if (!RaftFleet.confirm(move.group(), view).equals(move.group().confirmed())) {
      return new Blocked("membership changed");
    }

    try {
      fleet.remaining(end);
      var current = snapshot.get();
      fleet.remaining(end);

      var blocked = check(approval, current);
      if (blocked.isPresent()) {
        return blocked.get();
      }

      return hold(new Held(approval, view, current), end);
    } catch (RequestTimeoutException timeoutFailure) {
      return new Blocked("reservation timed out");
    }
  }

  Optional<Blocked> check(Approval approval, Conditions current) {
    if (!eligible(approval, current)) {
      return Optional.of(new Blocked("check the placement and probe reports"));
    }

    if (!approval.canProceed(current.available())) {
      return Optional.of(new Blocked("not enough votes during the move"));
    }

    return Optional.empty();
  }

  // Replay all the planned groups in order so the first group still gets first pick of a spare.
  private boolean eligible(Approval approval, Conditions current) {
    var plan = approval.plan();
    if (fleet.hosts().stream().noneMatch(host -> host.name().equals(plan.host()))) {
      return false;
    }

    var enrolled = plan.steps().stream().map(step -> step.advice().group()).toList();
    var placement = new Placement(fleet.hosts(), enrolled);
    var advice =
        switch (plan.purpose()) {
          case DRAIN -> placement.drain(plan.host());
          case REPAIR -> placement.repair(plan.host(), current.reports());
        };

    return advice.contains(approval.move())
        && (plan.purpose() == Purpose.DRAIN || !current.available().contains(plan.host()));
  }

  // Do the network and observation work outside this lock. Charge the wait for the lock to the
  // same deadline. Leave a previous reservation in place even if its owner stopped waiting.
  private synchronized Result hold(Held request, long end) throws InterruptedException {
    fleet.remaining(end);

    var approval = request.approval();
    var plan = approval.plan();
    var previous = plans.get(plan.id());
    if (previous != null && !previous.equals(plan)) {
      return new Blocked("plan ID already in use");
    }

    var held = groups.get(approval.group());
    if (held != null) {
      return held.approval().equals(approval) ? held : new Blocked("another move for this group");
    }

    var host = approval.move().add();
    int taken = used.getOrDefault(host.name(), 0);
    if (taken >= host.free()) {
      return new Blocked("no space on " + host.name());
    }

    used.put(host.name(), taken + 1);
    plans.put(plan.id(), plan);
    groups.put(approval.group(), request);
    return request;
  }
}
