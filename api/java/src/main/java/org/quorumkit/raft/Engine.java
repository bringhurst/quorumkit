package org.quorumkit.raft;

import com.google.errorprone.annotations.Var;
import java.time.Duration;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Optional;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionException;
import java.util.concurrent.CompletionStage;
import java.util.concurrent.Executor;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.Function;
import java.util.function.Supplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.NativeHandle;
import org.quorumkit.internal.SnapshotSlots;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.NativeDriver.Op;
import org.quorumkit.raft.NativeDriver.Request;
import org.quorumkit.raft.NativeDriver.RequestKind;
import org.quorumkit.raft.NativeDriver.Response;

/// What if Alice and Bob both get a reply in the same heartbeat? The driver can commit both
/// commands at once. Each caller needs the result at their own index. A reader can see the state
/// after both commands.
///
/// Run one event at a time on the owner thread. Save each result until the callers have had a
/// chance to claim it. Publish the state and status together after applying the whole batch.
@NullMarked
final class Engine<S, C, R> {
  private record View<S>(S state, Status status) {}

  final Raft config;
  final NativeDriver driver;
  private final StateMachine<S, C, R> machine;
  private final EventLoop loop;
  final SnapshotTimer snapshots;
  private final List<Pending<?>> waiting = new ArrayList<>();
  private final SnapshotInterest.Scope snapshotScope = new SnapshotInterest.Scope();
  private final Map<Long, Applied<R>> applied = new HashMap<>();
  private final AtomicBoolean closing = new AtomicBoolean();
  private final CompletableFuture<Boolean> stopped = new CompletableFuture<>();
  private final boolean simulated;
  private Transport.Registration registration = () -> {};
  private Runnable cancelTick = () -> {};
  private volatile View<S> view;
  private volatile Diagnostics diagnostics;
  final NativeDriver.Reports reports;
  private long voterChange;
  private boolean sharedTransfers;

  /// Replay the store before binding the network route. A simulation can pass the same native
  /// handle across a restart because it owns the disk outside the lifetime of this engine.
  static <S, C, R> Replica<S, C, R> open(
      Raft config,
      StateMachine<S, C, R> machine,
      EventLoop loop,
      long seed,
      Optional<NativeDriver> restart) {
    var driver = restart.orElseGet(NativeDriver::new);
    try {
      var request = new Request();
      boolean simulated = config.directory.isEmpty() && config.transport.isPresent();
      if (restart.isEmpty()) {
        if (config.installs.isPresent()) {
          if (machine.snapshots().isEmpty()) {
            throw new IllegalArgumentException("Configure a snapshot codec for receiving images");
          }
          config.installs.orElseThrow().attach(driver, loop, /* incoming= */ true);
        }

        request
            .text(config.group)
            .text(config.peer)
            .peers(config.initial.orElse(List.of()))
            .text(config.directory);
        request.write(config.initial.isPresent() ? 1 : 0);
        request.text(machine.snapshotFormat().map(Raft::id).orElse(""));

        boolean solo = config.directory.isEmpty() && !simulated;
        request.number(seed).count(solo ? 10 : 500).count(solo ? 0 : 500).count(solo ? 2 : 50);
      }

      long started = loop.now();
      var reports = new NativeDriver.Reports();
      var first =
          driver.step(
              started,
              restart.isPresent() ? Op.RESTART : Op.OPEN,
              request,
              machine.snapshots(),
              ignored -> {},
              reports);
      var engine =
          new Engine<>(config, machine, loop, driver, simulated, first.response(), reports);
      engine.accept(first, started);
      config.transport.ifPresent(network ->
          engine.registration = network.bind(config.group, config.peer, engine::receive));
      return new Replica<>(engine);
    } catch (RuntimeException | Error failure) {
      if (restart.isEmpty()) {
        driver.close();
      }

      throw failure;
    }
  }

  private Engine(
      Raft config,
      StateMachine<S, C, R> machine,
      EventLoop loop,
      NativeDriver driver,
      boolean simulated,
      Response initial,
      NativeDriver.Reports reports) {
    this.reports = reports;
    this.config = config;
    this.machine = machine;
    this.loop = loop;
    snapshots = new SnapshotTimer(loop, closing::get);
    this.driver = driver;
    this.simulated = simulated;
    view = new View<>(machine.initialState(), initial.status);
    diagnostics = Diagnostics.opened(initial.log);
  }

  Status status() {
    ensureOpen();
    return view.status();
  }

  Diagnostics diagnostics() {
    return diagnostics;
  }

  S local() {
    ensureOpen();
    return view.state();
  }

  private void ensureOpen() {
    if (closing.get()) {
      throw new IllegalStateException("Replica closed");
    }
  }

  /// Restore any snapshot first. Later commands in the batch start from that state. Once the new
  /// view is visible, send the waiting packets and replace the election or heartbeat timer.
  private void accept(NativeDriver.Turn<S> turn, long started) {
    @Var S state = view.state();
    var response = turn.response();
    var events = response.events;
    for (int kind = events.update(); kind != 0; kind = events.update()) {
      var position = new CommitPosition(config.group, events.number(), events.number());
      if (kind == 2) {
        // The owner decoded this image before the driver changed the log.
        var candidate = turn.candidate().orElseThrow();
        diagnostics = diagnostics.applying(response.log, Optional.of(candidate.image()));
        state = candidate.state();
        reports.installs = reports.installs.loaded(candidate.image().install());
      } else {
        diagnostics = diagnostics.applying(response.log, Optional.empty());
        var next =
            machine.apply(
                state, machine.commands().decode(events.bytes(NativeDriver.MAX_COMMAND_BYTES)));
        state = next.state();
        applied.put(position.index(), new Applied<>(position, next.result()));
      }

      // A later callback in this batch can fail before we publish the view. Keep this
      // position for diagnosis. A reader must still wait for the whole batch.
      diagnostics = diagnostics.applied(position, kind == 2);
    }

    view = new View<>(state, response.status);
    for (int left = events.requests(); left > 0; left--) {
      long id = events.number();
      var kind = events.kind();
      var peer = events.text();
      var packet = events.bytes();

      // The driver encoded the image inside this event. Charge that time to the install.
      long deadline =
          kind == RequestKind.SNAPSHOT
              ? Math.addExact(started, config.installMillis)
              : Math.addExact(loop.now(), 300);
      new Exchange(id, peer, deadline).send(packet, kind);
    }

    events.end();
    diagnostics = diagnostics.drained(response.log);
    cancelTick.run();
    cancelTick =
        loop.schedule(
            response.deadline,
            () -> {
              if (!closing.get()) {
                event(Op.TICK, new Request());
              }
            });
  }

  /// Let every waiter inspect this batch before the next event clears its results. A failed
  /// application callback can leave Java behind the driver, so stop the replica on failure.
  private Response event(Op op, Request request) {
    return event(op, request, loop.now());
  }

  private Response event(Op op, Request request, long started) {
    try {
      applied.clear();
      var turn =
          driver.step(
              started,
              op,
              request,
              machine.snapshots(),
              image -> diagnostics = diagnostics.preparing(image),
              reports);
      var before = view.status();
      accept(turn, started);
      var response = turn.response();

      // One event can cancel catch-up and admit a second request for the same learner.
      // Mark the new attempt before the first caller checks the result.
      if (op == Op.VOTERS && response.code == 0) {
        voterChange++;
      }

      waiting.removeIf(pending -> pending.check(loop));
      if (before.appliedIndex() != response.status.appliedIndex()
          || before.snapshotIndex() != response.status.snapshotIndex()) {
        snapshots.changed();
      } else if (before.lastIndex() != response.status.lastIndex()
          || before.role() != response.status.role()
          || before.changingVoters() != response.status.changingVoters()
          || op == Op.COMPLETE) {
        snapshots.replayProgress();
      }
      return response;
    } catch (Throwable failure) {
      stop(failure);
      throw failure;
    }
  }

  private CompletionStage<byte[]> receive(String sender, byte[] bytes) {
    // A custom transport can have a larger limit than the native voter.
    // Refuse the packet before copying it into the owner's queue.
    try {
      Raft.id(sender);
      checkSize("Raft request", bytes.length, NativeDriver.MAX_PACKET_BYTES);
    } catch (IllegalArgumentException | RejectedException failure) {
      return CompletableFuture.failedFuture(failure);
    }

    var result = new CompletableFuture<byte[]>();
    var packet = new Request().text(sender).payload(bytes);
    enqueue(
        result,
        () -> {
          var response = event(Op.RECEIVE, packet);
          requireSuccess(response);
          result.complete(response.reply);
        });

    return result;
  }

  // Only the owner settles a call. The alarm and the transport callback can both reach
  // its queue. The second one must leave the next exchange alone.
  private final class Exchange {
    private final long id;
    private final String peer;
    private final long deadline;
    private Runnable cancel = () -> {};
    private boolean settled;

    Exchange(long id, String peer, long deadline) {
      this.id = id;
      this.peer = peer;
      this.deadline = deadline;
    }

    void send(byte[] request, RequestKind kind) {
      cancel = loop.schedule(deadline, () -> complete(new byte[0]));
      if (loop.now() >= deadline) {
        return;
      }

      // The exchange alarm settles the Raft ticket. Only the transport
      // knows when it has finished with the packet, even after close.
      boolean image = kind == RequestKind.SNAPSHOT;
      Runnable release = sharedTransfers && image ? driver.holdTransfer(id) : () -> {};
      try {
        var link = config.transport.orElseThrow();
        var sent =
            image && link instanceof SimulatedNetwork.Channel channel
                ? channel.offer(config.peer, peer, request, release)
                : link.send(config.group, config.peer, peer, request);

        // Post even an immediate reply. A nested driver event would interrupt publication.
        sent.whenComplete((bytes, failure) -> {
          release.run();
          if (!closing.get()) {
            // Settle the original ticket on the owner. Keep an oversized
            // reply out of the event queue even if the owner has paused.
            var reply =
                failure == null && bytes != null && bytes.length <= NativeDriver.MAX_PACKET_BYTES
                    ? bytes
                    : new byte[0];
            loop.post(() -> complete(reply));
          }
        });
      } catch (RuntimeException unavailable) {
        release.run();
        loop.post(() -> complete(new byte[0]));
      } catch (Error failure) {
        release.run();
        throw failure;
      }
    }

    private void complete(byte[] bytes) {
      if (settled || closing.get()) {
        return;
      }

      settled = true;
      cancel.run();
      // A busy owner can dequeue the reply before an overdue alarm. The deadline wins ties.
      var reply = loop.now() < deadline ? bytes : new byte[0];
      event(Op.COMPLETE, new Request().text(peer).number(id).payload(reply));
    }
  }

  private void enqueue(CompletableFuture<?> result, Runnable work) {
    ensureOpen();
    loop.post(() -> {
      try {
        ensureOpen();
        work.run();
      } catch (Throwable failure) {
        result.completeExceptionally(failure);
      }
    });
  }

  // A waiter only inspects the published view or checks an existing read token.
  // It cannot advance the driver and invalidate another waiter's observation.
  private static final class Pending<T> {
    final CompletableFuture<T> result = new CompletableFuture<>();
    private Supplier<Optional<T>> observe = Optional::empty;
    private Runnable cancel = () -> {};
    private final long deadline;
    private volatile boolean admitted;

    Pending(long deadline) {
      this.deadline = deadline;
    }

    boolean check(EventLoop loop) {
      if (!result.isDone()) {
        try {
          var answer = observe.get();

          // The owner can finish a slow application before the caller wakes to time out.
          // Use the same deadline here as at admission, even for a single-voter commit.
          if (loop.now() >= deadline) {
            fail(new RequestTimeoutException());
          } else {
            answer.ifPresent(result::complete);
          }
        } catch (RuntimeException failure) {
          fail(failure);
        }
      }

      if (result.isDone()) {
        cancel.run();
        return true;
      }

      return false;
    }

    // A caller can leave while the owner encodes the command. Take the same lock to withdraw
    // the request or hand it to the driver. Release it before any disk or application work.
    synchronized void admit(long now) {
      if (result.isDone() || now >= deadline) {
        throw new RequestTimeoutException();
      }
      admitted = true;
    }

    synchronized boolean withdraw() {
      result.cancel(false);
      return admitted;
    }

    void fail(Throwable failure) {
      result.completeExceptionally(admitted ? new OutcomeUnknownException(failure) : failure);
    }
  }

  /// Start one request and check its progress after each event. The caller can time out while its
  /// request is still in the queue. Once a write reaches the driver, losing the reply leaves the
  /// result unknown. The caller must check for a saved result before trying again.
  private <T> T ask(Duration timeout, Function<Pending<T>, Supplier<Optional<T>>> start)
      throws InterruptedException {
    loop.checkBlocking();
    if (Thread.currentThread().isInterrupted()) {
      throw new InterruptedException("Interrupted before queueing a Raft request");
    }

    long deadline = Math.addExact(loop.now(), Raft.millis(timeout));
    var pending = new Pending<T>(deadline);
    enqueue(
        pending.result,
        () -> {
          if (pending.result.isDone() || loop.now() >= deadline) {
            pending.fail(new RequestTimeoutException());
            return;
          }

          try {
            pending.observe = start.apply(pending);
            if (!pending.check(loop)) {
              waiting.add(pending);
            }
          } catch (Throwable failure) {
            pending.fail(failure);
          }
        });

    try {
      return loop.await(pending.result, deadline);
    } catch (InterruptedException interrupted) {
      Thread.currentThread().interrupt();
      if (pending.withdraw()) {
        throw new InterruptedWriteException(interrupted);
      }
      throw interrupted;
    } catch (RequestTimeoutException timeoutFailure) {
      throw pending.withdraw() ? new OutcomeUnknownException(timeoutFailure) : timeoutFailure;
    } finally {
      pending.result.cancel(false);
    }
  }

  private static void requireSuccess(Response response) {
    if (response.code != 0) {
      throw new RejectedException(response.error);
    }
  }

  long leaderTerm() {
    var status = status();
    if (!status.leaderReady() || status.transferring()) {
      throw new NotLeaderException();
    }

    return status.term();
  }

  private void checkTerm(long term) {
    if (leaderTerm() != term) {
      throw new NotLeaderException();
    }
  }

  long awaitLeader(Duration timeout) throws InterruptedException {
    return ask(
        timeout,
        ignored ->
            () ->
                status().leaderReady() && !status().transferring()
                    ? Optional.of(status().term())
                    : Optional.empty());
  }

  S readAtLeast(CommitPosition position, Duration timeout) throws InterruptedException {
    if (!config.group.equals(position.group())) {
      throw new IllegalArgumentException("Position belongs to another group");
    }

    return ask(
        timeout,
        ignored ->
            () -> {
              // Wait for the host to publish the application state. The driver can then check
              // the term against the committed log or the snapshot that covers this index.
              if (status().appliedIndex() < position.index()) {
                return Optional.empty();
              }

              var request =
                  new Request()
                      .text(position.group())
                      .number(position.term())
                      .number(position.index());
              var check = driver.call(loop.now(), Op.CHECK_APPLIED, request);
              if (check.code != 0) {
                throw new IllegalArgumentException("Position does not match the committed log");
              }

              return Optional.of(local());
            });
  }

  S awaitIndex(long index, Duration timeout) throws InterruptedException {
    return ask(
        timeout,
        ignored ->
            () -> status().appliedIndex() >= index ? Optional.of(local()) : Optional.empty());
  }

  private static void checkSize(String field, int size, int limit) {
    if (size > limit) {
      throw new RejectedException(field + ": " + size + " bytes, limit " + limit);
    }
  }

  Applied<R> submit(long term, C command, Duration timeout) throws InterruptedException {
    return ask(
        timeout,
        pending -> {
          checkTerm(term);
          var bytes = machine.commands().encode(command);
          checkSize("Raft command", bytes.length, NativeDriver.MAX_COMMAND_BYTES);
          var request = new Request().number(term).payload(bytes);
          pending.admit(loop.now());
          var response = event(Op.SUBMIT, request);
          pending.admitted = response.id != 0;
          requireSuccess(response);

          return () -> {
            var result = applied.get(response.id);
            if (result != null && result.position().term() == term) {
              return Optional.of(result);
            }

            checkTerm(term);
            return Optional.empty();
          };
        });
  }

  S read(long term, Duration timeout) throws InterruptedException {
    return quorumRead(term, timeout, Op.READ, ignored -> local());
  }

  Membership readMembership(long term, Duration timeout) throws InterruptedException {
    return quorumRead(term, timeout, Op.READ_MEMBERSHIP, Response::membership);
  }

  private <T> T quorumRead(long term, Duration timeout, Op op, Function<Response, T> finish)
      throws InterruptedException {
    return ask(
        timeout,
        pending -> {
          checkTerm(term);
          var response = event(op, new Request().number(term));
          requireSuccess(response);

          var token = new Request().number(response.id);
          pending.cancel = () -> driver.call(loop.now(), Op.CANCEL_READ, token);
          return () -> {
            var check = driver.call(loop.now(), Op.CHECK_READ, token);
            if (check.code == 1) {
              return Optional.empty();
            }

            pending.cancel = () -> {};
            requireSuccess(check);
            return Optional.of(finish.apply(check));
          };
        });
  }

  CompletionStage<Optional<CommitPosition>> export(Backup request, Executor worker) {
    ensureOpen();
    if (simulated) {
      throw new IllegalStateException("Use a live voter for a backup");
    }
    var format =
        machine
            .snapshotFormat()
            .orElseThrow(() -> new IllegalStateException("Configure a snapshot codec"));
    var options = request.encode(config.group, format);
    return CompletableFuture.supplyAsync(() -> copy(options), worker).minimalCompletionStage();
  }

  private Optional<CommitPosition> copy(byte[] options) {
    loop.checkBlocking();
    try (var job = new NativeHandle.Export(options)) {
      // Only selection runs on the owner. Both the reservation and the
      // ready marker can need a directory sync on another volume.
      Optional<CommitPosition> selected =
          ask(
              config.timeout,
              ignored -> {
                var cut = pin(job);
                return () -> Optional.of(cut);
              });
      if (selected.isPresent()) {
        job.finish();
      }
      return selected;
    } catch (InterruptedException interrupted) {
      Thread.currentThread().interrupt();
      throw new CompletionException(interrupted);
    }
  }

  private Optional<CommitPosition> pin(NativeHandle.Export job) {
    try {
      return driver.pin(job).map(cut -> new CommitPosition(config.group, cut.term(), cut.index()));
    } catch (IllegalStateException failure) {
      stop(failure);
      throw failure;
    }
  }

  void shareSnapshotTransfers(TransferPool pool) throws InterruptedException {
    Objects.requireNonNull(pool);
    ask(
        config.timeout,
        pending -> {
          if (machine.snapshots().isEmpty()) {
            throw new IllegalStateException("Configure a snapshot codec");
          }
          pending.admit(loop.now());
          try {
            pool.attach(driver, loop, /* incoming= */ false);
            sharedTransfers = true;
          } catch (IllegalArgumentException | RejectedException refused) {
            pending.admitted = false;
            throw refused;
          } catch (IllegalStateException failure) {
            stop(failure);
            throw failure;
          }
          return () -> Optional.of(true);
        });
  }

  void paceSnapshotTransfers(SnapshotPool.Rate rate) throws InterruptedException {
    ask(
        config.timeout,
        pending -> {
          if (machine.snapshots().isEmpty()) {
            throw new IllegalStateException("Configure a snapshot codec");
          }
          long now = loop.now();
          pending.admit(now);
          try {
            if (!driver.paceSnapshotTransfers(now, rate)) {
              pending.admitted = false;
              throw new IllegalArgumentException("Invalid or repeated snapshot transfer rate");
            }
          } catch (IllegalStateException failure) {
            stop(failure);
            throw failure;
          }
          return () -> Optional.of(true);
        });
  }

  SnapshotPlan planSnapshot(SnapshotPolicy policy, SnapshotPolicy.Check check)
      throws InterruptedException {
    return ask(
        config.timeout,
        ignored -> {
          if (machine.snapshots().isEmpty()) {
            throw new IllegalStateException("Configure a snapshot codec");
          }
          var plan = driver.planSnapshot(loop.now(), policy, check);
          return () -> Optional.of(plan);
        });
  }

  SnapshotInterest requestSnapshot(long minimum) throws InterruptedException {
    if (minimum < 0 || minimum == Long.MAX_VALUE) {
      throw new IllegalArgumentException("Leave room for the next Raft entry");
    }
    return ask(
        config.timeout,
        ignored -> {
          if (machine.snapshots().isEmpty()) {
            throw new IllegalStateException("Configure a snapshot codec");
          }
          try {
            var interest = driver.requestCapture(loop.now(), minimum, config.group, snapshotScope);
            return () -> Optional.of(interest);
          } catch (IllegalStateException failure) {
            stop(failure);
            throw failure;
          }
        });
  }

  SnapshotInterest checkSnapshot(SnapshotInterest.Wait pending) throws InterruptedException {
    return requestSnapshot(pending.targetOn(snapshotScope));
  }

  void scheduleSnapshots(SnapshotPool pool, SnapshotPool.Request request, Duration validFor)
      throws InterruptedException {
    if (request.check() != SnapshotPolicy.Check.ROUTINE || request.minimum() != 0) {
      throw new IllegalArgumentException("Schedule routine checks at the current applied index");
    }
    // Include queue time in the life of this allowance. A voter can
    // receive the reading long after the caller measured the volume.
    long expires = Math.addExact(loop.now(), Raft.millis(validFor));
    ask(
        config.timeout,
        ignored -> {
          if (machine.snapshots().isEmpty()) {
            throw new IllegalStateException("Configure a snapshot codec");
          }
          snapshots.start(
              expires,
              () -> {
                long deadline =
                    Math.min(expires, Math.addExact(loop.now(), Raft.millis(config.timeout)));
                return checkedCapture(pool, request, new Pending<>(deadline));
              });
          return () -> Optional.of(true);
        });
  }

  void stopSnapshots() throws InterruptedException {
    ask(
        config.timeout,
        ignored -> {
          snapshots.disable();
          return () -> Optional.of(true);
        });
  }

  SnapshotPool.Result saveUnderPolicy(
      SnapshotPool pool, SnapshotPool.Request request, Duration timeout)
      throws InterruptedException {
    return ask(
        timeout,
        pending -> {
          var result = checkedCapture(pool, request, pending);
          return () -> Optional.of(result);
        });
  }

  private SnapshotPool.Result checkedCapture(
      SnapshotPool pool, SnapshotPool.Request request, Pending<?> pending) {
    try {
      return capture(pool, request, pending);
    } finally {
      // An interrupted waiter cannot free buffers still in use by the owner.
      // Release after the last codec or bridge call, even on failure.
      driver.releaseCapture();
    }
  }

  private SnapshotPool.Result capture(
      SnapshotPool pool, SnapshotPool.Request request, Pending<?> pending) {
    var codec =
        machine
            .snapshots()
            .orElseThrow(() -> new IllegalStateException("Configure a snapshot codec"));
    long now = loop.now();
    long tick = pool.tick(loop, now);
    SnapshotSlots.Offer offer;
    try {
      offer = pool.reserve(driver, request, now, tick, pending.deadline);
    } catch (IllegalStateException failure) {
      stop(failure);
      throw failure;
    }
    if (offer.outcome() != 1) {
      return SnapshotPool.skip(offer, currentCut(), now, tick);
    }

    // The owner runs no intervening events. Freeze the bytes before giving
    // the decoder a chance to change its input. Discard its private state.
    var state = codec.encode(local());
    if (state.length > request.maxStateBytes()) {
      throw new RejectedException("Snapshot exceeds the declared encoder limit");
    }
    var image = new Request(state);
    Objects.requireNonNull(codec.decode(state));

    // Withdrawal or expiration wins up to this point. Use the same instant
    // for the native ticket check. After admission a lost answer is unknown.
    ensureOpen();
    long started = loop.now();
    pending.admit(started);
    var response = event(Op.PUBLISH_CAPTURE, image, started);
    if (response.code == Response.SNAPSHOT_FULL) {
      // The private stage failed before rename. The bridge uses the event
      // number field for its next check on the original voter clock.
      var delay =
          response.id > started
              ? Optional.of(Duration.ofMillis(response.id - started))
              : Optional.<Duration>empty();
      return new SnapshotPool.Retry(currentCut(), delay);
    }
    requireSuccess(response);
    var cut = currentCut().orElseThrow();
    if (cut.index() != offer.index()) {
      var failure = new IllegalStateException("Raft published a different snapshot cut");
      stop(failure);
      throw failure;
    }
    return new SnapshotPool.Saved(cut, NativeDriver.action(offer.trigger()));
  }

  private Optional<CommitPosition> currentCut() {
    return diagnostics
        .log()
        .snapshot()
        .map(cut -> new CommitPosition(config.group, cut.term(), cut.index()));
  }

  void snapshot() throws InterruptedException {
    ask(
        config.timeout,
        ignored -> {
          var codec =
              machine
                  .snapshots()
                  .orElseThrow(() -> new IllegalStateException("Configure a snapshot codec"));

          // Check the encoded state before copying it into a bridge request. A learner
          // may need this whole image after the leader compacts the log.
          var state = codec.encode(local());
          if (state.length > NativeDriver.MAX_SNAPSHOT_BYTES) {
            reports.saves.add(SnapshotSave.tooLarge(loop.now(), state.length));
            throw new RejectedException(
                "Snapshot state: "
                    + state.length
                    + " bytes, limit "
                    + NativeDriver.MAX_SNAPSHOT_BYTES);
          }

          requireSuccess(event(Op.SNAPSHOT, new Request().payload(state)));
          return () -> Optional.of(true);
        });
  }

  // An immediate edit takes its guard from this owner event. Only a read can give the caller
  // a quorum-confirmed list to save for later.
  private Membership localGuard() {
    var current = status();
    if (current.changingVoters()) {
      throw new RejectedException("A voter change is already in progress");
    }

    return new Membership(
        config.group,
        current.term(),
        current.appliedIndex(),
        current.configurationIndex(),
        current.voters(),
        current.oldVoters(),
        Optional.empty());
  }

  CommitPosition change(
      long term, Optional<Membership> expected, String peer, boolean add, Duration timeout)
      throws InterruptedException {
    return ask(
        timeout,
        pending -> {
          checkTerm(term);
          var guard = expected.orElseGet(this::localGuard);
          if (!guard.stable()) {
            throw new StaleMembershipException();
          }

          var voters = new ArrayList<>(guard.voters());
          if (voters.contains(peer) == add) {
            throw new RejectedException("Check the current voter list");
          }

          if (add) {
            voters.add(Raft.id(peer));
          } else {
            voters.remove(peer);
          }

          var target = Raft.voters(voters.toArray(String[]::new));
          var request =
              new Request()
                  .text(guard.group())
                  .number(guard.term())
                  .number(guard.configurationIndex())
                  .peers(guard.voters())
                  .peers(target);

          pending.admit(loop.now());
          var change = event(Op.VOTERS, request);
          pending.admitted = change.code == 0;
          if (change.code == Response.STALE_MEMBERSHIP) {
            throw new StaleMembershipException();
          }

          requireSuccess(change);

          long attempt = voterChange;
          return () -> changed(term, attempt, target);
        });
  }

  // The joint entry already names the target. Wait for the final entry to apply in the same
  // term. Removing this leader can make it step down as it commits that entry.
  private Optional<CommitPosition> changed(long term, long attempt, List<String> target) {
    var status = status();
    if (attempt != voterChange || status.term() != term) {
      throw new IllegalStateException("Another term or voter change started");
    }

    if (status.changingVoters()
        || !status.oldVoters().isEmpty()
        || status.appliedIndex() < status.configurationIndex()) {
      checkTerm(term);
      return Optional.empty();
    }

    if (status.voters().size() != target.size() || !status.voters().containsAll(target)) {
      throw new IllegalStateException("The voter change stopped before the target applied");
    }

    return Optional.of(new CommitPosition(config.group, term, status.configurationIndex()));
  }

  void transfer(long term, String peer, Duration timeout) throws InterruptedException {
    ask(
        timeout,
        ignored -> {
          checkTerm(term);

          // A transfer to ourselves queues no election. Waiting for the next
          // term would turn a bad target into a timeout.
          if (config.peer.equals(peer)) {
            throw new IllegalArgumentException("Choose another voter to lead the group");
          }

          requireSuccess(event(Op.TRANSFER, new Request().number(term).text(Raft.id(peer))));

          return () ->
              status().term() > term && status().knownLeader().filter(peer::equals).isPresent()
                  ? Optional.of(true)
                  : Optional.empty();
        });
  }

  void close() {
    loop.checkBlocking();
    if (closing.compareAndSet(/* expectedValue= */ false, /* newValue= */ true)) {
      loop.postStop(() -> stop(new IllegalStateException("Replica closed")));
    }

    loop.awaitStop(stopped);
  }

  private void stop(Throwable failure) {
    closing.set(true);
    if (stopped.isDone()) {
      return;
    }

    diagnostics = diagnostics.stop();
    snapshots.stop();
    cancelTick.run();
    waiting.forEach(waiter -> waiter.fail(failure));
    waiting.clear();
    try {
      registration.close();
    } finally {
      if (simulated) {
        driver.stopOwner();
      } else {
        driver.close();
        // A file voter releases its lease here. A shared timeline belongs
        // to the host and can still have work for the other voters.
        if (!(loop instanceof Timeline)) {
          loop.shutdown();
        }
      }
      stopped.complete(true);
    }
  }
}
