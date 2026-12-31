package org.quorumkit.paxos;

import java.io.IOException;
import java.util.Arrays;
import java.util.List;
import java.util.Optional;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionException;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import org.checkerframework.checker.nullness.qual.Nullable;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.transport.Transport;

/// Can Alice cancel while the ferry office takes over? A prepare can recover old commands. Her
/// command first enters the log at submit. Take the same lock for admission and withdrawal, then
/// let go before the first disk write. A slow disk must leave Alice free to stop waiting.
@NullMarked
final class Service<S, R> {
  private static final long RETRY_NANOS = TimeUnit.MILLISECONDS.toNanos(50);
  private static final Codec<byte[]> BYTES = Codec.of(byte[]::clone, byte[]::clone);

  @FunctionalInterface
  interface Open<S, R> {
    Replica<S, byte[], R> open(StateMachine<S, byte[], R> rule) throws IOException;
  }

  record Answer<S, R>(S state, Optional<R> result) {}

  private static final class Call<S, R> {
    final Optional<byte[]> command;
    final long deadline;
    final CompletableFuture<Answer<S, R>> reply = new CompletableFuture<>();
    boolean admitted;

    // Only the owner uses the timer and the ticket.
    boolean started;
    long prepareWait = RETRY_NANOS;
    List<Step.Packet> lastRetry = List.of();
    long slot;
    Optional<ReadBarrier> ticket = Optional.empty();

    Call(Optional<byte[]> command, long deadline) {
      this.command = command;
      this.deadline = deadline;
    }
  }

  // A save can enter a full window where even a fresh read would need another slot.
  private static final class Save {
    final CompletableFuture<Client.Checkpoint> result = new CompletableFuture<>();
    int waiting;
    boolean started;
  }

  private record Turn<S, R>(
      @Nullable Call<S, R> call, Inbox.@Nullable Packet packet, @Nullable Save save) {}

  private final PaxosGroup group;
  private final int peer;
  private final Transport transport;
  private final CompletableFuture<Boolean> started = new CompletableFuture<>();
  private final CompletableFuture<Boolean> stopped = new CompletableFuture<>();
  private volatile @Nullable Thread owner;

  private final Inbox inbox;
  private @Nullable Call<S, R> pending;
  private @Nullable Save save;
  private @Nullable CheckpointPolicy policy;
  private volatile Optional<Status> status = Optional.empty();
  private Optional<String> saveFailure = Optional.empty();
  private boolean closed;

  // The owner sends one window per tick. Let the other peers drain their inboxes between windows.
  private boolean more;
  private long retryAt;

  private Service(PaxosGroup group, int peer, Transport transport) {
    this.group = group;
    this.peer = peer;
    this.transport = transport;
    inbox = new Inbox(group, System::nanoTime);
  }

  static <S, C, R> Client<S, C, R> start(
      PaxosGroup group,
      int peer,
      StateMachine<S, C, R> machine,
      Transport transport,
      Open<S, R> open)
      throws IOException {
    if (peer < 0 || peer >= group.size()) {
      throw new IllegalArgumentException("Peer outside the Paxos group");
    }

    // Keep the original bytes to match an applied command, even if the decoder reuses its input.
    var rule =
        StateMachine.returningCustomResult(
            machine.initialState(),
            BYTES,
            (state, bytes) -> machine.apply(state, machine.commands().decode(bytes.clone())));
    var application =
        machine
            .snapshots()
            .map(codec -> rule.snapshotsWith(machine.snapshotFormat().orElseThrow(), codec))
            .orElse(rule);
    var service = new Service<S, R>(group, peer, transport);
    Thread.ofPlatform().name("quorumkit-paxos-" + peer).start(() -> service.run(open, application));
    try {
      service.started.join();
    } catch (CompletionException failure) {
      throw problem(failure.getCause());
    }
    return new Client<>(service, machine.commands());
  }

  PaxosGroup group() {
    return group;
  }

  private void run(Open<S, R> open, StateMachine<S, byte[], R> rule) {
    owner = Thread.currentThread();
    try {
      var route = transport.bind(group.group(), peer, this::receive);
      try (var replica = open.open(rule)) {
        status = Optional.of(replica.status());
        started.complete(true);
        pump(replica);
      } finally {
        route.close();
      }
    } catch (Throwable failure) {
      if (failure instanceof InterruptedException) {
        Thread.currentThread().interrupt();
      }
      stop(failure);
      started.completeExceptionally(failure);
    } finally {
      stopped.complete(true);
    }
  }

  synchronized InboxStatus inbox() {
    return inbox.status();
  }

  synchronized void configure(CheckpointPolicy next) {
    if (closed || group.checkpointFormat().isEmpty()) {
      throw new IllegalStateException("Open a checkpoint group first");
    }

    policy = next;
    notifyAll();
  }

  synchronized Client.Progress progress() {
    var request = save;
    return new Client.Progress(
        status.orElseThrow(),
        request != null && request.started,
        request == null ? 0 : request.waiting,
        saveFailure);
  }

  Client.Checkpoint saveCheckpoint(long deadline)
      throws IOException, TimeoutException, InterruptedException {
    checkBlocking();
    if (Thread.currentThread().isInterrupted()) {
      throw new InterruptedException("Interrupted before checkpoint");
    }
    if (group.checkpointFormat().isEmpty()) {
      throw new IllegalStateException("Choose checkpoint storage when creating the group");
    }

    Save request;
    synchronized (this) {
      if (closed) {
        throw new IllegalStateException("Paxos client closed");
      }
      if (save == null) {
        save = new Save();
      }
      request = save;
      request.waiting++;
      notifyAll();
    }

    try {
      return request.result.get(Math.max(0, deadline - System.nanoTime()), TimeUnit.NANOSECONDS);
    } catch (ExecutionException failure) {
      throw problem(failure.getCause());
    } finally {
      synchronized (this) {
        // Withdrawing the last caller can only stop a save still in the queue.
        if (--request.waiting == 0 && !request.started && save == request) {
          save = null;
        }
      }
    }
  }

  private synchronized boolean receive(int sender, byte[] bytes) {
    if (closed
        || sender < 0
        || sender >= group.size()
        || sender == peer
        || bytes.length > group.packetLimit()
        || !inbox.offer(sender, bytes)) {
      return false;
    }

    notifyAll();
    return true;
  }

  // Wake for a caller or a retry even when other peers keep filling the inbox.
  private synchronized @Nullable Turn<S, R> next() throws InterruptedException {
    while (!closed) {
      var call = pending;
      var active = policy;
      if (save == null
          && active != null
          && saveFailure.isEmpty()
          && active.due(status.orElseThrow())) {
        save = new Save();
      }

      var request = save;
      // A checkpoint through a live marker would erase the evidence for the read.
      // Keep pumping its retries and replies until it finishes or the caller leaves.
      if (request != null && (call == null || call.ticket.isEmpty())) {
        request.started = true;
        return new Turn<>(null, null, request);
      }
      if (call != null && !call.started) {
        call.started = true;
        return new Turn<>(call, null, null);
      }

      boolean retry = more || call != null;
      long remaining = retryAt - System.nanoTime();
      if (retry && remaining <= 0) {
        return new Turn<>(call, null, null);
      }

      var packet = inbox.poll();
      if (packet != null) {
        return new Turn<>(call, packet, null);
      }

      if (retry) {
        TimeUnit.NANOSECONDS.timedWait(this, remaining);
      } else {
        wait();
      }
    }
    return null;
  }

  private void pump(Replica<S, byte[], R> replica) throws IOException, InterruptedException {
    while (true) {
      var turn = next();
      if (turn == null) {
        return;
      }

      var request = turn.save();
      if (request != null) {
        checkpoint(replica, request);
        continue;
      }

      var call = turn.call();
      var packet = turn.packet();
      if (packet != null) {
        publish(replica, call, replica.receive(packet.sender, packet.bytes));
      } else {
        tick(replica, call);
      }

      if (call != null
          && !call.admitted
          && replica.status().phase() == Status.Phase.LEADER
          && admit(call)) {
        issue(replica, call);
      }
    }
  }

  // Keep the monitor free while a codec or disk blocks. The owner alone
  // can change the application between reading the old cut and saving it.
  private void checkpoint(Replica<S, byte[], R> replica, Save request) throws IOException {
    long previous = replica.status().cut();
    try {
      long cut = replica.saveCheckpoint();
      synchronized (this) {
        status = Optional.of(replica.status());
        save = null;
        saveFailure = Optional.empty();
        request.result.complete(new Client.Checkpoint(cut, cut > previous));
      }
    } catch (IOException | RuntimeException | Error failure) {
      var message = failure.toString();
      synchronized (this) {
        save = null;
        saveFailure = Optional.of(message);
        request.result.completeExceptionally(failure);
      }

      // A bad encoding needs attention. Keep serving incoming votes and allow
      // a manual retry. Never keep running on a failed journal.
      if (failure instanceof RuntimeException && !replica.stopped()) {
        return;
      }
      throw failure;
    }
  }

  private void tick(Replica<S, byte[], R> replica, @Nullable Call<S, R> call) throws IOException {
    if (call == null || call.admitted) {
      more = false;
      publish(replica, call, replica.retry());
      retryAt = System.nanoTime() + RETRY_NANOS;
      return;
    }
    if (replica.status().phase() == Status.Phase.LEADER) {
      return;
    }

    Step<byte[], R> step;
    try {
      step = takeover(replica, call);
    } catch (LimitException limit) {
      refuse(call, limit);
      return;
    }
    publish(replica, call, step);

    // Give a slow promise or checkpoint page time to get back.
    retryAt = System.nanoTime() + call.prepareWait;
    if (call.lastRetry.isEmpty()) {
      call.prepareWait = Math.min(2 * call.prepareWait, TimeUnit.SECONDS.toNanos(5));
    }
  }

  // A new ballot changes every page identity. Retry the missing pages first. If the next timer
  // finds exactly the same requests, the source may have lost its copy. Start a new ballot.
  private Step<byte[], R> takeover(Replica<S, byte[], R> replica, Call<S, R> call)
      throws IOException {
    var before = replica.status();
    if (before.phase() == Status.Phase.PREPARING) {
      var step = replica.retry();
      if (replica.status().ballot() != before.ballot()) {
        // We still needed a quorum. The driver has already started a new ballot.
        call.lastRetry = List.of();
        return step;
      }

      if (!sameRequests(call.lastRetry, step.outgoing())) {
        if (!call.lastRetry.isEmpty()) {
          call.prepareWait = RETRY_NANOS;
        }
        call.lastRetry = step.outgoing();
        return step;
      }
    }

    call.lastRetry = List.of();
    return replica.prepare();
  }

  private static boolean sameRequests(List<Step.Packet> previous, List<Step.Packet> current) {
    if (previous.size() != current.size()) {
      return false;
    }

    for (int i = 0; i < current.size(); i++) {
      var a = previous.get(i);
      var b = current.get(i);
      if (a.to() != b.to() || !Arrays.equals(a.bytes(), b.bytes())) {
        return false;
      }
    }
    return true;
  }

  private void issue(Replica<S, byte[], R> replica, Call<S, R> call) throws IOException {
    Step<byte[], R> step;
    try {
      if (call.command.isPresent()) {
        step = replica.submit(call.command.orElseThrow());
        call.slot = step.submittedSlot();
      } else {
        step = replica.beginReadBarrier();
        call.ticket = step.startedRead();
      }
    } catch (LimitException limit) {
      refuse(call, limit);
      return;
    }

    publish(replica, call, step);
    retryAt = System.nanoTime() + RETRY_NANOS;
  }

  private void publish(
      Replica<S, byte[], R> replica, @Nullable Call<S, R> call, Step<byte[], R> step) {
    status = Optional.of(replica.status());
    for (var packet : step.outgoing()) {
      transport.send(group.group(), peer, packet.to(), packet.bytes());
    }

    if (step.more()) {
      more = true;
      retryAt = System.nanoTime() + RETRY_NANOS;
    } else if (replica.status().phase() != Status.Phase.LEADER) {
      more = false;
    }

    if (call != null && call.admitted) {
      checkReceipt(replica, call, step);
    }
  }

  private void checkReceipt(Replica<S, byte[], R> replica, Call<S, R> call, Step<byte[], R> step) {
    if (replica.status().phase() != Status.Phase.LEADER) {
      fail(call, new IOException("Another proposer took over"));
      return;
    }

    if (call.ticket.isPresent()) {
      var result = replica.readThrough(call.ticket.orElseThrow());
      if (result.isPresent()) {
        finish(call, new Answer<>(result.orElseThrow().state(), Optional.empty()));
      }
      return;
    }

    for (var applied : step.applied()) {
      if (applied.slot() == call.slot
          && Arrays.equals(applied.command(), call.command.orElseThrow())) {
        finish(call, new Answer<>(replica.readLocal(), Optional.of(applied.result())));
        return;
      }
    }
  }

  Answer<S, R> call(Optional<byte[]> command, long deadline)
      throws IOException, TimeoutException, InterruptedException {
    checkBlocking();
    if (Thread.currentThread().isInterrupted()) {
      throw new InterruptedException("Interrupted before admission");
    }

    var call = new Call<S, R>(command, deadline);
    enqueue(call);

    try {
      return call.reply.get(Math.max(0, deadline - System.nanoTime()), TimeUnit.NANOSECONDS);
    } catch (InterruptedException interrupted) {
      Thread.currentThread().interrupt();
      if (withdraw(call)) {
        throw new InterruptedOrderException(interrupted);
      }
      throw interrupted;
    } catch (TimeoutException timeout) {
      if (withdraw(call)) {
        throw new OutcomeUnknownException(timeout);
      }
      throw timeout;
    } catch (ExecutionException failure) {
      var cause = failure.getCause();
      if (withdraw(call)) {
        throw new OutcomeUnknownException(cause == null ? failure : cause);
      }
      if (cause instanceof TimeoutException timeout) {
        throw timeout;
      }
      throw problem(cause);
    }
  }

  private synchronized void enqueue(Call<S, R> call) throws TimeoutException {
    if (closed) {
      throw new IllegalStateException("Paxos client closed");
    }
    if (call.deadline - System.nanoTime() <= 0) {
      throw new TimeoutException("Paxos deadline passed before admission");
    }
    if (pending != null) {
      throw new RejectedExecutionException("Paxos peer busy");
    }

    pending = call;
    notifyAll();
  }

  private synchronized boolean admit(Call<S, R> call) {
    if (pending != call) {
      return false;
    }
    if (call.deadline - System.nanoTime() <= 0) {
      fail(call, new TimeoutException("Paxos deadline passed during prepare"));
      return false;
    }

    var active = policy;
    var current = status.orElseThrow();
    if (active != null && active.low(current)) {
      if (active.due(current) && saveFailure.isEmpty()) {
        // Takeover spent the reserve. Let the owner save the recovered
        // prefix before it tries to assign this caller a slot.
        call.started = false;
      } else {
        fail(call, new RejectedExecutionException("Paxos needs a checkpoint before the next slot"));
      }
      return false;
    }

    call.admitted = true;
    return true;
  }

  private synchronized boolean withdraw(Call<S, R> call) {
    if (pending == call) {
      pending = null;
      notifyAll(); // A save may be waiting for this read ticket.
    }
    return call.admitted && call.command.isPresent();
  }

  private synchronized void finish(Call<S, R> call, Answer<S, R> answer) {
    if (pending == call) {
      pending = null;
      call.reply.complete(answer);
    }
  }

  private synchronized void refuse(Call<S, R> call, LimitException limit) {
    call.admitted = false;
    fail(call, limit);
  }

  private synchronized void fail(Call<S, R> call, Throwable failure) {
    if (pending == call) {
      pending = null;
      call.reply.completeExceptionally(failure);
    }
  }

  private static IOException problem(@Nullable Throwable cause) {
    if (cause instanceof RuntimeException failure) {
      throw failure;
    }
    if (cause instanceof Error failure) {
      throw failure;
    }
    return cause instanceof IOException failure ? failure : new IOException(cause);
  }

  private void checkBlocking() {
    if (owner == Thread.currentThread()) {
      throw new IllegalStateException("A Paxos peer cannot wait on its own thread");
    }
  }

  private synchronized void stop(Throwable failure) {
    closed = true;
    inbox.clear();
    if (pending != null) {
      fail(pending, failure);
    }
    if (save != null) {
      save.result.completeExceptionally(failure);
      save = null;
    }
    notifyAll();
  }

  void close() {
    checkBlocking();
    stop(new IOException("Paxos client closed"));
    stopped.join();
  }
}
