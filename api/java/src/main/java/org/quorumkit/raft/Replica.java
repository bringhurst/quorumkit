package org.quorumkit.raft;

import java.time.Duration;
import java.util.Optional;
import java.util.concurrent.CompletionStage;
import java.util.concurrent.Executor;
import org.jspecify.annotations.NullMarked;

/// One peer in a Raft group. Live replicas accept concurrent calls from platform and virtual
/// threads. Use try-with-resources to release the store and transport registration.
///
/// When the next read goes to a nearby follower, pass along the position of the write:
///
/// ```
/// var alice = leader.submitWithPosition("Steve");
///
/// // Wait for Alice's correction. The follower may already have Bob's edit to Shirley.
/// var currentName = follower.readAtLeast(alice.position(), Duration.ofSeconds(2));
/// ```
///
/// Use [#readWithQuorum()] on the leader when the caller needs a linearizable answer.
///
/// @param <S> state visible to readers
/// @param <C> command written to the log
/// @param <R> result of applying one command
@NullMarked
public final class Replica<S, C, R> extends Operations<S, C, R> implements AutoCloseable {
  Replica(Engine<S, C, R> engine) {
    super(engine);
  }

  @Override
  long expectedTerm() {
    return engine.leaderTerm();
  }

  /// {@return the ID of this peer, available even after a crash}
  public String localPeer() {
    return engine.config.peer;
  }

  /// Report the last command or snapshot this application finished since opening. Pair this with
  /// [#group()] when reporting a disk or application failure. Later commands may have committed. A
  /// batch can still be in progress. Use [#readAtLeast] to wait for publication.
  ///
  /// @return the last successful update, empty before the first, available after shutdown
  public Optional<CommitPosition> lastUpdate() {
    return diagnostics().lastUpdate();
  }

  /// Read one immutable observation, even after a callback failed or the owner closed. This cannot
  /// acknowledge an update, send a reply or establish leadership.
  ///
  /// @return this open's driver positions and application progress
  public Diagnostics diagnostics() {
    return engine.diagnostics();
  }

  /// Read the last sender report without entering the voter loop or consuming a ticket.
  ///
  /// @return snapshot packet counts on this open, available after shutdown
  public SnapshotTransfers snapshotTransfers() {
    return engine.reports.transfers;
  }

  /// Copy the last checked snapshot offer and the host's activation counts. A retry may have
  /// reached a cut already covered by the local commit.
  ///
  /// @return receiver progress on this open, available after shutdown
  public Installations installations() {
    return engine.reports.installs;
  }

  /// Read the latest local save attempt without consuming a record. It remains available after
  /// shutdown and when a full batch dropped the record.
  ///
  /// @return the last attempt on this open, empty before the first
  public Optional<SnapshotSave> latestSnapshotSave() {
    return engine.reports.saves.latest();
  }

  /// Take completed saves and the drop count once per batch. A concurrent reader can take the batch
  /// first. This call never enters the voter thread.
  ///
  /// @return immutable records in completion order, available after shutdown
  public SnapshotSaves takeSnapshotSaves() {
    return engine.reports.saves.take();
  }

  /// Inspect the last local observation without contacting other peers. A metrics callback can read
  /// this snapshot on its own thread. Use the same snapshot for every gauge in a sample. Two calls
  /// can straddle an election.
  ///
  /// @return a snapshot of this peer's role, voters and progress
  /// @throws IllegalStateException if this replica has stopped
  public Status status() {
    return engine.status();
  }

  /// Read the last published local state. It may be stale.
  ///
  /// @return immutable state through the most recent local application batch
  /// @throws IllegalStateException if this replica has stopped
  public S readLocal() {
    return engine.local();
  }

  /// Wait for local application through the given entry, including recovery from a snapshot.
  ///
  /// @param position confirmed position from a command or voter change in this group
  /// @param timeout time to wait for the local applied index to catch up
  /// @return local state through that entry and possibly later commands
  /// @throws IllegalArgumentException if the group or term conflicts with the local history
  /// @throws RequestTimeoutException if the peer falls short of the index at the deadline
  /// @throws InterruptedException if interrupted while waiting for the peer
  public S readAtLeast(CommitPosition position, Duration timeout) throws InterruptedException {
    return engine.readAtLeast(position, timeout);
  }

  /// Wait for local progress after a status sample. A watch can sample the index before reading,
  /// wait here if the value is unchanged and then repeat its quorum read.
  ///
  /// @param observedIndex last [Status#appliedIndex()] seen by the caller
  /// @param timeout time to wait for at least one more entry to apply
  /// @throws RequestTimeoutException if the index has yet to advance at the deadline
  /// @throws InterruptedException if interrupted while waiting for progress
  public void awaitAppliedAfter(long observedIndex, Duration timeout) throws InterruptedException {
    engine.awaitIndex(Math.incrementExact(observedIndex), timeout);
  }

  /// Check this peer's current term without waiting for an election.
  ///
  /// @return a handle tied to the current election term
  /// @throws NotLeaderException if this peer is still waiting to lead or is handing off leadership
  public Leadership<S, C, R> requireLeadership() {
    return new Leadership<>(engine, expectedTerm());
  }

  /// Wait for this peer to lead. A different peer winning the election leaves this call waiting.
  ///
  /// @param timeout time to wait for this peer to accept leader operations
  /// @return a handle for the term in which this peer became ready
  /// @throws RequestTimeoutException if this peer is still waiting at the deadline
  /// @throws InterruptedException if interrupted during the wait
  public Leadership<S, C, R> awaitLeadership(Duration timeout) throws InterruptedException {
    return new Leadership<>(engine, engine.awaitLeader(timeout));
  }

  /// Share outgoing snapshot capacity before sending the first offer on this open replica. The
  /// transport keeps its reservation through completion even if the replica times out.
  ///
  /// @param pool one pool for several voters
  /// @throws IllegalArgumentException for a closed, mismatched or repeated pool
  /// @throws RejectedException if another thread is attaching to the pool
  /// @throws IllegalStateException if closed or the state machine has no snapshot codec
  /// @throws OutcomeUnknownException if the owner may have attached before a timeout
  /// @throws InterruptedException if interrupted while waiting for the owner
  public void shareSnapshotTransfers(TransferPool pool) throws InterruptedException {
    engine.shareSnapshotTransfers(pool);
  }

  /// Set the outgoing snapshot rate once on this open replica. Each request, including a retry,
  /// spends its entire packet size before the owner reads the image. All destinations share the
  /// burst. A new open starts with pacing off.
  ///
  /// @param rate bytes per second and a burst large enough for any snapshot packet (68 MiB works)
  /// @throws IllegalArgumentException if the burst is too small or a rate is already set
  /// @throws IllegalStateException if closed or the state machine has no snapshot codec
  /// @throws OutcomeUnknownException if the owner may have set the rate before a timeout
  /// @throws InterruptedException if interrupted while waiting for the owner
  public void paceSnapshotTransfers(SnapshotPool.Rate rate) throws InterruptedException {
    engine.paceSnapshotTransfers(rate);
  }

  /// Ask the owner to check the applied prefix between events. The result starts no writer or
  /// timer. Another event can advance the log before [#saveSnapshot()] takes its own cut.
  ///
  /// @param policy local limits
  /// @param check reason for asking
  /// @return the local sample and scheduling decision on this open
  /// @throws IllegalStateException if closed or the state machine has no snapshot codec
  /// @throws RequestTimeoutException if the configured deadline expires
  /// @throws InterruptedException if interrupted while waiting for the owner
  public SnapshotPlan planSnapshot(SnapshotPolicy policy, SnapshotPolicy.Check check)
      throws InterruptedException {
    return engine.planSnapshot(policy, check);
  }

  /// Check for a local capture after application, on an age alarm and whenever this call replaces
  /// the volume reading. The voter runs the codec synchronously. Use a pool that outlives this
  /// schedule. Give each open its own reading and call again to refresh it before expiry.
  ///
  /// @param pool process allowance for this volume
  /// @param request routine check with minimum zero and a recent volume allowance
  /// @param validFor time the allowance remains valid from this call, including queue time
  /// @throws InterruptedException if interrupted while waiting for registration
  /// @throws IllegalArgumentException for a manual request or nonpositive lifetime
  public void scheduleSnapshots(SnapshotPool pool, SnapshotPool.Request request, Duration validFor)
      throws InterruptedException {
    engine.scheduleSnapshots(pool, request, validFor);
  }

  /// Return to manual capture after any running save finishes.
  ///
  /// @throws InterruptedException if interrupted while waiting for the voter
  public void stopSnapshots() throws InterruptedException {
    engine.stopSnapshots();
  }

  /// {@return the local schedule and last result, available after close}
  public SnapshotSchedule snapshotSchedule() {
    return engine.snapshots.view();
  }

  /// Combine a request with earlier work on this voter. On READY the owner can try to save through
  /// the greatest pending minimum with [#saveSnapshot(SnapshotPool, SnapshotPool.Request,
  /// Duration)]. This check starts no writer. BEHIND leaves a future request with the caller.
  ///
  /// @param minimum inclusive index, zero for the current applied position
  /// @return the published cut and any pending work
  /// @throws InterruptedException if interrupted while waiting for the check
  public SnapshotInterest requestSnapshot(long minimum) throws InterruptedException {
    return engine.requestSnapshot(minimum);
  }

  /// Check the original target after a save or another owner event.
  ///
  /// @param pending a wait issued by this open replica
  /// @return the current cut and the disposition of this request
  /// @throws IllegalArgumentException if the wait belongs to a different open
  /// @throws InterruptedException if interrupted while waiting for the check
  public SnapshotInterest checkSnapshot(SnapshotInterest.Wait pending) throws InterruptedException {
    return engine.checkSnapshot(pending);
  }

  /// Save the current state and compact the log through its applied index. Choose the snapshot
  /// format with [org.quorumkit.machine.StateMachine#snapshotsWith] before opening the replica. The
  /// encoded state can use up to 64 MiB. A refusal leaves the previous image and log intact.
  ///
  /// @throws IllegalStateException if the state machine has no snapshot codec
  /// @throws RejectedException if the driver refuses the snapshot
  /// @throws RequestTimeoutException if the configured deadline expires
  /// @throws InterruptedException if interrupted while waiting for the snapshot
  public void saveSnapshot() throws InterruptedException {
    engine.snapshot();
  }

  /// Reserve space before the owner encodes and checks its application state. A failed codec leaves
  /// the log in place. Check [#latestSnapshotSave()] after a lost answer.
  ///
  /// @param pool shared staging allowance for this volume
  /// @param request local trigger, encoder limits and current space reading
  /// @param timeout time for admission, encoding and publication
  /// @return the durable cut, a retry after a full private stage or the reason the encoder did not
  ///   run
  /// @throws InterruptedException if interrupted before publication starts
  /// @throws RequestTimeoutException if the deadline passes before publication starts
  /// @throws OutcomeUnknownException if the caller loses the answer after admission
  public SnapshotPool.Result saveSnapshot(
      SnapshotPool pool, SnapshotPool.Request request, Duration timeout)
      throws InterruptedException {
    return engine.saveUnderPolicy(pool, request, timeout);
  }

  /// Copy a published snapshot into a private local queue. The worker reserves space before the
  /// voter selects the image. The selected bytes survive later saves and close. Losing a waiter
  /// does not cancel a copy. Inspect the original job before trying again.
  ///
  /// @param request source enrollment, job, minimum cut and space limits
  /// @param worker executor on a separate platform thread for local I/O
  /// @return the cut after local publication, empty if the voter has no suitable image
  /// @throws IllegalStateException if the voter is closed or has no snapshot codec
  public CompletionStage<Optional<CommitPosition>> exportSnapshot(Backup request, Executor worker) {
    return engine.export(request, worker);
  }

  /// Release local resources. Membership changes go through [Leadership#removeVoter].
  @Override
  public void close() {
    engine.close();
  }
}
