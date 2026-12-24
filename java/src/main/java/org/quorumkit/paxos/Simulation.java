package org.quorumkit.paxos;

import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.PriorityQueue;
import java.util.SplittableRandom;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.StateMachine;

/// Can a new cashier recover an order before anyone gets a receipt? Prepare peer 0, drain the
/// network and submit an order. Deliver one accept in a group of three, then crash peer 0. Two
/// disks have the order. Ask the next leader to find it.
///
/// One platform thread runs the real peers. The seed determines virtual packet delays. Your calls
/// determine elections, retries, partitions and crashes. Keep the workload, driver version and
/// [#trace] with a failing seed. Each run starts with empty disks.
///
/// @param <S> application state
/// @param <C> command type
/// @param <R> receipt type
@NullMarked
public final class Simulation<S, C, R> implements AutoCloseable {
  private record Delivery(long time, long sequence, int sender, Step.Packet packet) {}

  private final Thread owner = Thread.currentThread();
  private final Paxos group;
  private final StateMachine<S, C, R> machine;
  private final SplittableRandom delays;
  private final List<Store> disks = new ArrayList<>();
  private final Map<Integer, Replica<S, C, R>> running = new HashMap<>();
  private final List<List<Step.Applied<C, R>>> receipts = new ArrayList<>();
  private final Map<Long, byte[]> chosen = new HashMap<>();
  private final boolean[] isolated;
  private final PriorityQueue<Delivery> network =
      new PriorityQueue<>(
          Comparator.comparingLong(Delivery::time).thenComparingLong(Delivery::sequence));
  private final List<String> events = new ArrayList<>();
  private long now;
  private long next;
  private boolean closed;

  /// Open every peer with its own simulated disk.
  ///
  /// @param group fixed membership and quorum sizes
  /// @param seed seed for the packet schedule
  /// @param machine deterministic application rule shared by the peers
  /// @throws IOException if a peer cannot read its store
  public Simulation(Paxos group, long seed, StateMachine<S, C, R> machine) throws IOException {
    this.group = group;
    this.machine = machine;
    delays = new SplittableRandom(seed);
    isolated = new boolean[group.size()];
    events.add("seed " + seed + " " + group);

    try {
      for (int peer = 0; peer < group.size(); peer++) {
        disks.add(Store.memory());
        receipts.add(new ArrayList<>());
        restart(peer);
      }
    } catch (IOException | RuntimeException | Error failure) {
      close();
      throw failure;
    }
  }

  /// Try to lead the log with a fresh ballot.
  ///
  /// @param peer proposer to start
  /// @throws IOException if the local promise cannot be saved
  public void prepare(int peer) throws IOException {
    var replica = active(peer);
    events.add(now + " prepare " + peer);
    record(peer, replica.prepare());
  }

  /// Submit without delivering any packets. Match the order to a result in [#applied].
  ///
  /// @param peer prepared leader
  /// @param command order to replicate
  /// @return assigned slot
  /// @throws IOException if the leader cannot save its vote
  public long submit(int peer, C command) throws IOException {
    var replica = active(peer);
    events.add(now + " submit " + peer);
    var step = replica.submit(command);
    record(peer, step);
    return step.submittedSlot();
  }

  /// Give one peer a timeout. A leader repeats its accepts and decisions.
  ///
  /// @param peer peer whose timer fired
  /// @throws IOException if a fresh ballot cannot be saved
  public void retry(int peer) throws IOException {
    var replica = active(peer);
    events.add(now + " retry " + peer);
    record(peer, replica.retry());
  }

  private void record(int peer, Step<C, R> step) {
    for (var result : step.applied()) {
      events.add(now + " apply " + peer + " " + result.slot());
      var bytes = machine.commands().encode(result.command());
      var earlier = chosen.putIfAbsent(result.slot(), bytes.clone());
      if (earlier != null && !Arrays.equals(earlier, bytes)) {
        throw new IllegalStateException("Conflicting receipts: " + events);
      }
      receipts.get(peer).add(result);
    }

    for (var packet : step.outgoing()) {
      schedule(peer, packet);
    }
  }

  private void schedule(int sender, Step.Packet packet) {
    long time = now + delays.nextLong(1, 13);
    events.add(now + " send " + next + " " + sender + " -> " + packet.to() + " at " + time);
    network.add(new Delivery(time, next++, sender, packet));
  }

  /// Give a copy of the next packet its own delivery time.
  ///
  /// @throws java.util.NoSuchElementException if the network is empty
  public void duplicateNext() {
    checkOpen();
    var first = network.element();
    events.add(now + " duplicate " + first.sequence());
    schedule(first.sender(), first.packet());
  }

  /// Discard the next packet.
  ///
  /// @throws java.util.NoSuchElementException if the network is empty
  public void dropNext() {
    checkOpen();
    var first = network.remove();
    events.add(now + " drop " + first.sequence());
  }

  /// Run the next delivery in virtual time. Break ties in send order. A stopped sender's packets
  /// can still arrive. A stopped destination loses incoming packets.
  ///
  /// @return true if a packet left the queue, including a packet lost to a partition
  /// @throws IOException if the recipient cannot save its reply
  public boolean deliverNext() throws IOException {
    checkOpen();
    var first = network.poll();
    if (first == null) {
      return false;
    }

    now = first.time();
    int to = first.packet().to();
    var destination = running.get(to);
    if (destination == null || isolated[first.sender()] || isolated[to]) {
      events.add(now + " drop " + first.sequence());
    } else {
      events.add(now + " deliver " + first.sequence());
      record(to, destination.receive(first.sender(), first.packet().bytes()));
    }
    return true;
  }

  /// Deliver all queued packets and the replies they generate.
  ///
  /// @throws IOException if a peer cannot save its reply
  public void drain() throws IOException {
    while (deliverNext()) {
      // A delivery can queue more packets at a later virtual time.
    }
  }

  /// Cut all links to a peer until [#healNetwork].
  ///
  /// @param peer endpoint to isolate
  public void isolate(int peer) {
    checkOpen();
    isolated[peer] = true;
    events.add(now + " isolate " + peer);
  }

  /// Reconnect the group. Lost messages stay lost until a peer retries.
  public void healNetwork() {
    checkOpen();
    Arrays.fill(isolated, /* val= */ false);
    events.add(now + " heal");
  }

  /// Discard a peer's volatile state. Keep its disk and packets already sent.
  ///
  /// @param peer running peer to stop
  public void crash(int peer) {
    active(peer).close();
    running.remove(peer);
    events.add(now + " crash " + peer);
  }

  /// Recover a stopped peer as a follower with a fresh application state.
  ///
  /// @param peer peer to reopen from disk
  /// @throws IOException if the peer cannot read its store
  public void restart(int peer) throws IOException {
    checkOpen();
    if (running.containsKey(peer)) {
      throw new IllegalStateException("Peer already running");
    }

    running.put(peer, group.open(peer, disks.get(peer), machine));
    receipts.get(peer).clear();
    events.add(now + " start " + peer);
  }

  /// Inspect local progress.
  ///
  /// @param peer running peer to inspect
  /// @return its ballot and delivery cursor
  public Status status(int peer) {
    return active(peer).status();
  }

  /// Read the sign at one shop. It may be stale.
  ///
  /// @param peer running peer to inspect
  /// @return local application state
  public S readLocal(int peer) {
    return active(peer).readLocal();
  }

  /// Find the receipts a peer can print.
  ///
  /// @param peer peer to inspect
  /// @return orders and results applied since its last start
  public List<Step.Applied<C, R>> applied(int peer) {
    checkOpen();
    return List.copyOf(receipts.get(peer));
  }

  /// {@return seed, group and ordered events through the last delivery}
  public List<String> trace() {
    checkOpen();
    return List.copyOf(events);
  }

  private Replica<S, C, R> active(int peer) {
    checkOpen();
    var replica = running.get(peer);
    if (replica == null) {
      throw new IllegalStateException("Peer not running: " + peer);
    }
    return replica;
  }

  private void checkOpen() {
    if (Thread.currentThread() != owner || closed) {
      throw new IllegalStateException("Wrong thread or closed simulation");
    }
  }

  /// Close the running peers on the opening thread and discard the packet queue.
  @Override
  public void close() {
    if (!closed) {
      checkOpen();
      running.values().forEach(Replica::close);
      network.clear();
      closed = true;
    }
  }
}
