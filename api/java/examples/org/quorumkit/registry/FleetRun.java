package org.quorumkit.registry;

import java.time.Duration;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.Supplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.registry.Placement.Wait;
import org.quorumkit.registry.RaftFleet.Plan;
import org.quorumkit.registry.RaftFleet.Step;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.VoterMove.StartLearner;

/// Which groups moved off C? Visit the approved groups in plan order. A stall in inventory costs
/// one share of the time. The order book and printer can still move. Each group keeps its receipts.
@NullMarked
public final class FleetRun {
  /// Keep the original advice even when the operator skips this group.
  public record Result(Step step, Optional<Approval> approval, Optional<VoterMove.Report> attempt) {
    public String group() {
      return step.advice().group().name();
    }

    public String explain() {
      if (step.advice() instanceof Wait wait) {
        return wait.explain();
      }

      if (attempt.isEmpty()) {
        return group() + (approval.isPresent() ? ": not started" : ": not approved");
      }

      var move = attempt.get();
      var message = group() + ": " + move.outcome() + " at " + move.stage();
      return switch (move.outcome()) {
        case BLOCKED, FAILED -> message + ", " + move.reason();
        default -> message;
      };
    }
  }

  /// Pair the plan with the outcome of each group in the order the operator saw them.
  public record Report(Plan plan, List<Result> groups) {
    @SuppressWarnings("Var") // Copy the rows before assigning the field.
    public Report {
      groups = List.copyOf(groups);
    }

    public Result forGroup(String name) {
      return groups.stream()
          .filter(result -> result.group().equals(name))
          .findFirst()
          .orElseThrow(() -> new IllegalArgumentException("No plan for " + name));
    }

    public List<String> explain() {
      return groups.stream().map(Result::explain).toList();
    }
  }

  private final SpareSlots slots;
  private final Plan plan;
  private final Map<String, Approval> selected;
  private final VoterMove.Progress progress;
  private final AtomicBoolean started = new AtomicBoolean();
  private volatile Optional<Report> saved = Optional.empty();

  /// Approve any subset. Two plans with the same name can carry different observations.
  public FleetRun(SpareSlots slots, Plan plan, List<Approval> approvals) {
    this(slots, plan, approvals, VoterMove.Progress.IN_MEMORY);
  }

  FleetRun(SpareSlots slots, Plan plan, List<Approval> approvals, VoterMove.Progress progress) {
    this.slots = slots;
    this.plan = plan;
    selected = plan.selected(approvals);
    this.progress = progress;
  }

  /// Read the report once the run stops, including after an interruption.
  public Report report() {
    return saved.orElseThrow(() -> new IllegalStateException("Run has not finished"));
  }

  /// Run once under the host's clock. The operator keeps the reservation book and every replica. A
  /// second call after the run stops returns its report without contacting a peer.
  public Report apply(StartLearner start, Supplier<Conditions> snapshot, Duration timeout)
      throws InterruptedException {
    if (saved.isPresent()) {
      return saved.get();
    }

    var fleet = slots.fleet();
    long end = fleet.deadline(timeout);
    if (started.getAndSet(true)) {
      return report();
    }

    var attempts = new HashMap<String, VoterMove>();
    try {
      for (var step : plan.steps()) {
        var name = step.advice().group().name();
        var approval = selected.get(name);
        if (approval == null) {
          continue;
        }

        long until = fleet.share(end, selected.size() - attempts.size());
        var move = new VoterMove(slots, approval);
        attempts.put(name, move);
        move.applyUntil(start, snapshot, until, progress);
      }
    } finally {
      var rows = plan.steps().stream().map(step -> result(step, attempts)).toList();
      saved = Optional.of(new Report(plan, rows));
    }

    return report();
  }

  private Result result(Step step, Map<String, VoterMove> attempts) {
    var name = step.advice().group().name();
    var attempt = Optional.ofNullable(attempts.get(name)).flatMap(VoterMove::report);
    return new Result(step, Optional.ofNullable(selected.get(name)), attempt);
  }
}
