package org.quorumkit.paxos;

import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.PacketSchedule;
import org.quorumkit.machine.StateMachine;

/// Can a new leader recover a command before anyone gets a receipt? Prepare peer 0, drain the
/// network and submit a command. Deliver one accept in a group of three, then crash peer 0. Two
/// disks have the command. Ask the next leader to find it.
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
  private final Thread owner = Thread.currentThread();
  private final PaxosGroup group;
  private final StateMachine<S, C, R> machine;
  private final PacketSchedule network;
  private final List<Journal> disks = new ArrayList<>();
  private final Map<Integer, Replica<S, C, R>> running = new HashMap<>();
  private final List<List<Step.Applied<C, R>>> receipts = new ArrayList<>();
  private final Map<Long, byte[]> chosen = new HashMap<>();
  private final Map<Long, ReadBarrier> markers = new HashMap<>();
  private boolean closed;

  /// Open every peer with its own simulated disk.
  ///
  /// @param group fixed membership and voting policy
  /// @param seed seed for the packet schedule
  /// @param machine deterministic application rule shared by the peers
  /// @throws IOException if a peer cannot read its store
  public Simulation(PaxosGroup group, long seed, StateMachine<S, C, R> machine) throws IOException {
    this.group = group;
    this.machine = machine;
    network = new PacketSchedule(group.size(), seed, group.toString());

    try {
      for (int peer = 0; peer < group.size(); peer++) {
        var disk = Journal.memory();
        disks.add(disk);
        receipts.add(new ArrayList<>());
        running.put(peer, group.create(peer, disk, machine));
        network.record("start " + peer);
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
    network.record("prepare " + peer);
    record(peer, replica.prepare());
  }

  /// Submit without delivering any packets. Match the command to a result in [#applied].
  ///
  /// @param peer prepared leader
  /// @param command value to replicate
  /// @return assigned slot
  /// @throws IOException if the leader cannot save its vote
  public long submit(int peer, C command) throws IOException {
    var replica = active(peer);
    network.record("submit " + peer);
    var step = replica.submit(command);
    record(peer, step);
    return step.submittedSlot();
  }

  /// Ask for a fresh read without delivering the request packets.
  ///
  /// @param peer prepared leader
  /// @return ticket for this read
  /// @throws IOException if the marker could not be saved
  public ReadBarrier beginReadBarrier(int peer) throws IOException {
    var replica = active(peer);
    network.record("read " + peer);
    var step = replica.beginReadBarrier();
    record(peer, step);
    return step.startedRead().orElseThrow();
  }

  /// Check whether a peer applied a read marker.
  ///
  /// @param peer running learner
  /// @param ticket ticket from [#beginReadBarrier]
  /// @return the current state if the marker has applied here
  public Optional<ReadResult<S>> readThrough(int peer, ReadBarrier ticket) {
    return active(peer).readThrough(ticket);
  }

  /// Save a checkpoint through the last slot applied at this peer.
  ///
  /// @param peer running peer in a checkpoint group
  /// @return last slot included in the checkpoint
  /// @throws IOException if the disk could not save the checkpoint
  public long saveCheckpoint(int peer) throws IOException {
    long cut = active(peer).saveCheckpoint();
    network.record("checkpoint " + peer + " " + cut);
    return cut;
  }

  /// Ask another peer for a missing range or checkpoint. Use [#drain] to deliver the replies.
  ///
  /// @param peer running follower
  /// @param source peer to ask for decisions
  /// @throws IOException if the driver call fails
  public void catchUp(int peer, int source) throws IOException {
    var replica = active(peer);
    network.record("catch up " + peer + " from " + source);
    record(peer, replica.catchUp(source));
  }

  /// Give one peer a timeout. A leader repeats its accepts and decisions.
  ///
  /// @param peer peer whose timer fired
  /// @throws IOException if a fresh ballot cannot be saved
  public void retry(int peer) throws IOException {
    var replica = active(peer);
    network.record("retry " + peer);
    record(peer, replica.retry());
  }

  private void record(int peer, Step<C, R> first) throws IOException {
    for (var step = first; ; step = active(peer).retry()) {
      publish(peer, step);
      if (!step.more()) {
        return;
      }
    }
  }

  private void publish(int peer, Step<C, R> step) {
    for (var result : step.applied()) {
      network.record("apply " + peer + " " + result.slot());
      var bytes = machine.commands().encode(result.command());
      var earlier = chosen.putIfAbsent(result.slot(), bytes.clone());
      if (markers.containsKey(result.slot())
          || (earlier != null && !Arrays.equals(earlier, bytes))) {
        throw new IllegalStateException("Conflicting receipts: " + network.trace());
      }
      receipts.get(peer).add(result);
    }

    for (var marker : step.barriers()) {
      network.record("marker " + peer + " " + marker.slot() + " " + marker.ballot());
      var earlier = markers.putIfAbsent(marker.slot(), marker);
      if (chosen.containsKey(marker.slot()) || (earlier != null && !earlier.equals(marker))) {
        throw new IllegalStateException("Conflicting read markers: " + network.trace());
      }
    }

    for (var packet : step.outgoing()) {
      network.send(peer, packet.to(), packet::bytes);
    }
  }

  /// Give a copy of the next packet its own delivery time.
  ///
  /// @throws java.util.NoSuchElementException if the network is empty
  public void duplicateNext() {
    checkOpen();
    network.duplicateNext();
  }

  /// Discard the next packet.
  ///
  /// @throws java.util.NoSuchElementException if the network is empty
  public void dropNext() {
    checkOpen();
    network.dropNext();
  }

  /// Run the next delivery in virtual time. Break ties in send order. A stopped sender's packets
  /// can still arrive. A stopped destination loses incoming packets.
  ///
  /// @return true if a packet left the queue, including a packet lost to a partition
  /// @throws IOException if the recipient cannot save its reply
  public boolean deliverNext() throws IOException {
    checkOpen();
    return network.deliverNext(
        running::containsKey,
        (to, sender, packet) -> record(to, active(to).receive(sender, packet)));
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
    network.isolate(peer);
  }

  /// Reconnect the group. Lost messages stay lost until a peer retries.
  public void healNetwork() {
    checkOpen();
    network.heal();
  }

  /// Discard a peer's volatile state. Keep its disk and packets already sent.
  ///
  /// @param peer running peer to stop
  public void crash(int peer) {
    active(peer).close();
    running.remove(peer);
    network.record("crash " + peer);
  }

  /// Recover a stopped follower from its checkpoint or the initial state.
  ///
  /// @param peer peer to reopen from disk
  /// @throws IOException if the peer cannot read its store
  public void restart(int peer) throws IOException {
    checkOpen();
    if (running.containsKey(peer)) {
      throw new IllegalStateException("Peer already running");
    }

    running.put(peer, group.reopen(peer, disks.get(peer), machine));
    receipts.get(peer).clear();
    network.record("start " + peer);
  }

  /// Inspect local progress.
  ///
  /// @param peer running peer to inspect
  /// @return its ballot and delivery cursor
  public Status status(int peer) {
    return active(peer).status();
  }

  /// Read the local state at one peer. It may be stale.
  ///
  /// @param peer running peer to inspect
  /// @return local application state
  public S readLocal(int peer) {
    return active(peer).readLocal();
  }

  /// Find the receipts a peer can print.
  ///
  /// @param peer peer to inspect
  /// @return commands and results applied since its last start
  public List<Step.Applied<C, R>> applied(int peer) {
    checkOpen();
    return List.copyOf(receipts.get(peer));
  }

  /// {@return seed, group and ordered events through the last delivery}
  public List<String> trace() {
    checkOpen();
    return network.trace();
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
