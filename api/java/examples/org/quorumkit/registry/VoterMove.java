package org.quorumkit.registry;

import java.io.IOException;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import java.util.Set;
import java.util.concurrent.CompletionException;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.Supplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.raft.CommitPosition;
import org.quorumkit.raft.InterruptedWriteException;
import org.quorumkit.raft.Leadership;
import org.quorumkit.raft.Membership;
import org.quorumkit.raft.OutcomeUnknownException;
import org.quorumkit.raft.RejectedException;
import org.quorumkit.raft.Replica;
import org.quorumkit.raft.RequestTimeoutException;
import org.quorumkit.registry.SpareSlots.Blocked;
import org.quorumkit.registry.SpareSlots.Conditions;
import org.quorumkit.registry.SpareSlots.Held;

/// Can C leave once D gets a vote? Check the four voters against the receipt for adding D. Ask
/// again after a handoff. Each edit goes through Raft's two lists (Raft paper, section 6). One
/// operator owns this attempt and its report for the life of the maintenance window.
@NullMarked
public final class VoterMove {
  /// Start the approved learner within the time left. The host owns the replica and keeps it
  /// running even if this call loses the reply to a voter change.
  @FunctionalInterface
  public interface StartLearner {
    Replica<?, ?, ?> start(Held slot, Duration left) throws IOException, InterruptedException;
  }

  @FunctionalInterface
  interface Progress {
    Progress IN_MEMORY = (group, stage, receipt) -> {};

    void enter(String group, Stage stage, Optional<CommitPosition> receipt) throws IOException;
  }

  /// Name each step so a restart can locate the last operation in the move journal.
  public enum Stage {
    RESERVE,
    START,
    ADD,
    WAIT_FOR_LEARNER,
    CHECK_FOUR,
    TRANSFER,
    RECHECK_FOUR,
    REMOVE,
    CHECK_THREE
  }

  /// What the operator knows when the attempt returns. Check the receipts before retrying.
  public enum Outcome {
    DONE,
    BLOCKED,
    TIMED_OUT,
    UNKNOWN,
    INTERRUPTED,
    FAILED
  }

  /// Keep every receipt even if the next step fails. UNKNOWN names a change or handoff that can
  /// still finish. The last view can predate that step. Read the group again before deciding what
  /// to do next.
  public record Report(
      Approval approval,
      Stage stage,
      Outcome outcome,
      String reason,
      List<Stage> completed,
      List<Membership> views,
      List<Conditions> conditions,
      Optional<CommitPosition> added,
      Optional<CommitPosition> removed) {
    @SuppressWarnings("Var") // Copy the observations before assigning the record fields.
    public Report {
      completed = List.copyOf(completed);
      views = List.copyOf(views);
      conditions = List.copyOf(conditions);
    }
  }

  private final SpareSlots slots;
  private final RaftFleet fleet;
  private final Approval approval;
  private final AtomicBoolean started = new AtomicBoolean();
  private volatile Optional<Report> report = Optional.empty();

  public VoterMove(SpareSlots slots, Approval approval) {
    this.slots = slots;
    this.fleet = slots.fleet();
    this.approval = approval;
  }

  /// Inspect the result after interruption. A second call to apply returns the same report.
  public Optional<Report> report() {
    return report;
  }

  /// Run once. An overlapping call fails before it reaches the reservation book. A later call gets
  /// the saved result without contacting a peer. The host keeps any learner it started.
  public Report apply(StartLearner start, Supplier<Conditions> snapshot, Duration timeout)
      throws InterruptedException {
    if (report.isPresent()) {
      return report.get();
    }

    return applyUntil(start, snapshot, fleet.deadline(timeout), Progress.IN_MEMORY);
  }

  Report applyUntil(
      StartLearner start, Supplier<Conditions> snapshot, long deadline, Progress progress)
      throws InterruptedException {
    if (started.getAndSet(true)) {
      return report.orElseThrow(() -> new IllegalStateException("Move already running"));
    }

    return new Attempt(deadline, snapshot, progress).run(start);
  }

  private enum Handoff {
    NOT_STARTED,
    WAITING,
    CONFIRMED
  }

  // Only the caller that claimed the move writes these lists. Publish a copy when it stops.
  private final class Attempt {
    private final long end;
    private final Supplier<Conditions> snapshot;
    private final Progress progress;
    private final List<Stage> completed = new ArrayList<>();
    private final List<Membership> views = new ArrayList<>();
    private final List<Conditions> conditions = new ArrayList<>();

    private Optional<CommitPosition> added = Optional.empty();
    private Optional<CommitPosition> removed = Optional.empty();
    private Stage stage = Stage.RESERVE;
    private Handoff handoff = Handoff.NOT_STARTED;

    Attempt(long end, Supplier<Conditions> snapshot, Progress progress) {
      this.end = end;
      this.snapshot = snapshot;
      this.progress = progress;
    }

    Report run(StartLearner start) throws InterruptedException {
      try {
        return provision(start);
      } catch (OutcomeUnknownException unknown) {
        return finish(Outcome.UNKNOWN, unknown.toString());
      } catch (RequestTimeoutException expired) {
        return finish(stopped(Outcome.TIMED_OUT), "deadline passed");
      } catch (RejectedException refused) {
        return finish(Outcome.BLOCKED, refused.toString());
      } catch (InterruptedException interrupted) {
        Thread.currentThread().interrupt();
        var outcome =
            interrupted instanceof InterruptedWriteException
                ? Outcome.UNKNOWN
                : stopped(Outcome.INTERRUPTED);
        finish(outcome, "operator interrupted");
        throw interrupted;
      } catch (IOException failure) {
        if (Thread.currentThread().isInterrupted()) {
          finish(Outcome.INTERRUPTED, failure.toString());
          var interrupted = new InterruptedException("Interrupted during disk I/O");
          interrupted.initCause(failure);
          throw interrupted;
        }

        return finish(Outcome.FAILED, failure.toString());
      } catch (CompletionException | IllegalStateException failure) {
        return finish(stopped(Outcome.FAILED), failure.toString());
      } catch (RuntimeException failure) {
        finish(stopped(Outcome.FAILED), failure.toString());
        throw failure;
      }
    }

    // D can win the election with A and B even if C stops before it sees D as leader.
    private Outcome stopped(Outcome reason) {
      return handoff == Handoff.WAITING ? Outcome.UNKNOWN : reason;
    }

    private Report provision(StartLearner start) throws InterruptedException, IOException {
      var reservation = slots.reserveUntil(approval, this::observe, views::add, end);
      left();
      if (reservation instanceof Blocked blocked) {
        return finish(Outcome.BLOCKED, blocked.reason());
      }

      var held = (Held) reservation;
      if (!held.begin()) {
        return finish(Outcome.BLOCKED, "check the earlier attempt");
      }

      advance(Stage.START);
      var learner = start.start(held, left());
      if (!learner.group().equals(approval.group())
          || !learner.localPeer().equals(approval.learner())
          || !learner.status().voters().isEmpty()) {
        return finish(Outcome.BLOCKED, "expected the approved peer with an empty voter list");
      }

      return promote(learner);
    }

    private Report promote(Replica<?, ?, ?> learner) throws InterruptedException, IOException {
      advance(Stage.ADD);
      var route = fleet.route(approval.move().group()).orElseThrow();
      var peer = route.leader().find(left());
      if (!peer.group().equals(approval.group())) {
        return finish(Outcome.BLOCKED, "wrong group");
      }

      var leader = peer.requireLeadership();
      var blocked = check();
      if (blocked.isPresent()) {
        return finish(Outcome.BLOCKED, blocked.get().reason());
      }

      var receipt = leader.addVoterIfCurrent(approval.learner(), approval.original(), left());
      added = Optional.of(receipt);

      advance(Stage.WAIT_FOR_LEARNER);
      learner.readAtLeast(receipt, left());

      advance(Stage.CHECK_FOUR);
      var four = read(leader);
      if (!matches(four, receipt, approval.during())) {
        return finish(Outcome.BLOCKED, "check the four voters");
      }

      if (!peer.localPeer().equals(approval.retiring())) {
        return remove(leader, four);
      }

      return handOff(leader, learner, receipt);
    }

    private Report handOff(
        Leadership<?, ?, ?> leader, Replica<?, ?, ?> learner, CommitPosition receipt)
        throws InterruptedException, IOException {
      advance(Stage.TRANSFER);
      var blocked = check();
      if (blocked.isPresent()) {
        return finish(Outcome.BLOCKED, blocked.get().reason());
      }

      var time = left();
      handoff = Handoff.WAITING;
      leader.transferTo(approval.learner(), time);
      handoff = Handoff.CONFIRMED;

      advance(Stage.RECHECK_FOUR);
      var next = learner.awaitLeadership(left());
      var current = read(next);
      if (next.term() != leader.term() + 1 || !matches(current, receipt, approval.during())) {
        return finish(Outcome.BLOCKED, "check the handoff");
      }

      return remove(next, current);
    }

    private Report remove(Leadership<?, ?, ?> leader, Membership four)
        throws InterruptedException, IOException {
      advance(Stage.REMOVE);
      var blocked = check();
      if (blocked.isPresent()) {
        return finish(Outcome.BLOCKED, blocked.get().reason());
      }

      var receipt = leader.removeVoterIfCurrent(approval.retiring(), four, left());
      removed = Optional.of(receipt);

      advance(Stage.CHECK_THREE);
      var three = read(leader);
      if (!matches(three, receipt, approval.after())) {
        return finish(Outcome.BLOCKED, "check the final voters");
      }

      completed.add(stage);
      return finish(Outcome.DONE, "confirmed the final voters");
    }

    // Save a receipt before the next call can fail. Charge the write to this move's deadline.
    private void advance(Stage next) throws IOException {
      completed.add(stage);
      var receipt =
          switch (stage) {
            case ADD -> added;
            case REMOVE -> removed;
            default -> Optional.<CommitPosition>empty();
          };

      stage = next;
      progress.enter(approval.group(), next, receipt);
    }

    private Duration left() throws InterruptedException {
      return fleet.remaining(end);
    }

    private Conditions observe() {
      var current = snapshot.get();
      conditions.add(current);
      return current;
    }

    private Optional<Blocked> check() throws InterruptedException {
      left();
      var current = observe();
      left();
      return slots.check(approval, current);
    }

    private Membership read(Leadership<?, ?, ?> leader) throws InterruptedException {
      var view = leader.readMembership(left());
      views.add(view);
      return view;
    }

    // The leadership handle checks the term. A correction can advance the applied index. A later
    // change
    // can restore the same names at a different configuration index.
    private static boolean matches(Membership view, CommitPosition receipt, List<String> voters) {
      return view.stable()
          && view.group().equals(receipt.group())
          && view.configurationIndex() == receipt.index()
          && Set.copyOf(view.voters()).equals(Set.copyOf(voters));
    }

    private Report finish(Outcome outcome, String reason) {
      var result =
          new Report(
              approval, stage, outcome, reason, completed, views, conditions, added, removed);
      report = Optional.of(result);
      return result;
    }
  }
}
