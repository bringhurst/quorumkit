package org.quorumkit.paxos;

import java.io.IOException;
import java.util.ArrayDeque;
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

/// Can Ada cancel while a cashier is taking over? A prepare can recover earlier orders. Ada's
/// command first enters the log at submit. Take the same lock for admission and withdrawal, then
/// let go before the first disk write. A slow disk must leave Ada free to stop waiting.
@NullMarked
final class Service<S, R> {
  // Leave room for a reply from each voter for every slot in one native send window.
  private static final int MAX_PACKETS = 63 * 256;
  // A full promise or a round of pages from every voter can arrive at once.
  private static final int MAX_QUEUED_BYTES = Paxos.MAX_IMAGE_BYTES - 3;
  private static final long RETRY_NANOS = TimeUnit.MILLISECONDS.toNanos(50);
  private static final Codec<byte[]> BYTES = Codec.of(byte[]::clone, byte[]::clone);

  @FunctionalInterface
  interface Open<S, R> {
    Replica<S, byte[], R> open(StateMachine<S, byte[], R> rule) throws IOException;
  }

  record Answer<S, R>(S state, Optional<R> result) {}

  private static final class Packet {
    final int sender;
    final byte[] bytes;

    Packet(int sender, byte[] bytes) {
      this.sender = sender;
      this.bytes = bytes.clone();
    }
  }

  private static final class Call<S, R> {
    final Optional<byte[]> order;
    final long deadline;
    final CompletableFuture<Answer<S, R>> reply = new CompletableFuture<>();
    boolean admitted;

    // Only the owner uses the timer and the ticket.
    boolean started;
    long prepareWait = RETRY_NANOS;
    List<Step.Packet> lastRetry = List.of();
    long slot;
    Optional<ReadBarrier> ticket = Optional.empty();

    Call(Optional<byte[]> order, long deadline) {
      this.order = order;
      this.deadline = deadline;
    }
  }

  private record Turn<S, R>(@Nullable Call<S, R> call, @Nullable Packet packet) {}

  private final Paxos group;
  private final int peer;
  private final Transport transport;
  private final CompletableFuture<Boolean> started = new CompletableFuture<>();
  private final CompletableFuture<Boolean> stopped = new CompletableFuture<>();
  private volatile @Nullable Thread owner;

  private final ArrayDeque<Packet> packets = new ArrayDeque<>();
  private int queuedBytes;
  private @Nullable Call<S, R> pending;
  private boolean closed;

  // The owner sends one window per tick. Let the other peers drain their inboxes between windows.
  private boolean more;
  private long retryAt;

  private Service(Paxos group, int peer, Transport transport) {
    this.group = group;
    this.peer = peer;
    this.transport = transport;
  }

  static <S, C, R> Client<S, C, R> start(
      Paxos group, int peer, StateMachine<S, C, R> machine, Transport transport, Open<S, R> open)
      throws IOException {
    if (peer < 0 || peer >= group.size()) {
      throw new IllegalArgumentException("Peer outside the Paxos group");
    }

    // Keep the original bytes to match an applied order, even if the decoder reuses its input.
    var rule =
        StateMachine.returningCustomResult(
            machine.initialState(),
            BYTES,
            (state, bytes) -> machine.apply(state, machine.commands().decode(bytes.clone())));
    var application = machine.snapshots().map(rule::snapshotsWith).orElse(rule);
    var service = new Service<S, R>(group, peer, transport);
    Thread.ofPlatform().name("quorumkit-paxos-" + peer).start(() -> service.run(open, application));
    try {
      service.started.join();
    } catch (CompletionException failure) {
      throw problem(failure.getCause());
    }
    return new Client<>(service, machine.commands());
  }

  Paxos group() {
    return group;
  }

  private void run(Open<S, R> open, StateMachine<S, byte[], R> rule) {
    owner = Thread.currentThread();
    try {
      var route = transport.bind(group.group(), peer, this::receive);
      try (var replica = open.open(rule)) {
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

  private synchronized boolean receive(int sender, byte[] bytes) {
    if (closed
        || sender < 0
        || sender >= group.size()
        || sender == peer
        || packets.size() == MAX_PACKETS
        || bytes.length > group.packetLimit()
        || bytes.length > MAX_QUEUED_BYTES - queuedBytes) {
      return false;
    }

    packets.addLast(new Packet(sender, bytes));
    queuedBytes += bytes.length;
    notifyAll();
    return true;
  }

  // Wake for a caller or a retry even when other peers keep filling the inbox.
  private synchronized @Nullable Turn<S, R> next() throws InterruptedException {
    while (!closed) {
      var call = pending;
      if (call != null && !call.started) {
        call.started = true;
        return new Turn<>(call, null);
      }

      boolean retry = more || call != null;
      long remaining = retryAt - System.nanoTime();
      if (retry && remaining <= 0) {
        return new Turn<>(call, null);
      }

      var packet = packets.pollFirst();
      if (packet != null) {
        queuedBytes -= packet.bytes.length;
        return new Turn<>(call, packet);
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
      if (call.order.isPresent()) {
        step = replica.submit(call.order.orElseThrow());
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
          && Arrays.equals(applied.command(), call.order.orElseThrow())) {
        finish(call, new Answer<>(replica.readLocal(), Optional.of(applied.result())));
        return;
      }
    }
  }

  Answer<S, R> call(Optional<byte[]> order, long deadline)
      throws IOException, TimeoutException, InterruptedException {
    checkBlocking();
    if (Thread.currentThread().isInterrupted()) {
      throw new InterruptedException("Interrupted before admission");
    }

    var call = new Call<S, R>(order, deadline);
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

    call.admitted = true;
    return true;
  }

  private synchronized boolean withdraw(Call<S, R> call) {
    if (pending == call) {
      pending = null;
    }
    return call.admitted && call.order.isPresent();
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
    packets.clear();
    if (pending != null) {
      fail(pending, failure);
    }
    notifyAll();
  }

  void close() {
    checkBlocking();
    stop(new IOException("Paxos client closed"));
    stopped.join();
  }
}
