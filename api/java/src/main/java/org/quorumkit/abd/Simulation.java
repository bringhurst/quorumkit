package org.quorumkit.abd;

import java.io.IOException;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.PacketSchedule;
import org.quorumkit.machine.Codec;

/// What happens if every packet from Alice gets lost? Isolate the writer and try a write. After a
/// crash, reopen its disk. A neighbor that reads through that door can still find the new name.
///
/// Each peer runs the native register on the opening platform thread. The network advances by
/// packet deliveries. Choose when to crash, retry or partition the group. A direct [#write] or
/// [#read] runs until it gets an answer or the last packet leaves the network. Use [#beginWrite]
/// and [#beginRead] to interleave callers. Request numbers belong to this simulation alone.
///
/// @param <T> value on the sign
@NullMarked
public final class Simulation<T> implements AutoCloseable {
  private final Thread owner = Thread.currentThread();
  private final Abd group;
  private final byte[] initial;
  private final Codec<T> codec;
  private final PacketSchedule network;
  private final List<Store> disks = new ArrayList<>();
  private final Map<Integer, Register<T>> running = new HashMap<>();
  private final Map<Request, ReadResult<T>> answers = new HashMap<>();
  private final Map<Request, WriteReceipt> receipts = new HashMap<>();
  private boolean busy;
  private boolean closed;

  /// Open one register with a fresh disk at each peer.
  ///
  /// @param group register to simulate
  /// @param seed seed for virtual packet delays
  /// @param initial name before the first write
  /// @param codec agreed encoding of names
  /// @throws IOException if a peer cannot save its initial state
  public Simulation(Abd group, long seed, T initial, Codec<T> codec) throws IOException {
    this.group = group;
    this.initial = codec.encode(initial).clone();
    this.codec = codec;
    network = new PacketSchedule(group.size(), seed, group.toString());

    try {
      for (int peer = 0; peer < group.size(); peer++) {
        var disk = Store.inMemory();
        disks.add(disk);
        running.put(peer, group.create(peer, disk, initial, codec));
        network.record("start " + peer);
      }
    } catch (IOException | RuntimeException | Error failure) {
      close();
      throw failure;
    }
  }

  /// Read through a majority and finish the write-back.
  ///
  /// @param peer caller
  /// @return the name the caller copied
  /// @throws PendingException if the network empties before completion
  /// @throws IOException if a disk fails
  public T read(int peer) throws IOException {
    return readWithTag(peer).value();
  }

  /// Read and report the version of the answer.
  ///
  /// @param peer caller
  /// @return the name, its tag and the request number
  /// @throws PendingException if the network empties before completion
  /// @throws IOException if a disk fails
  public ReadResult<T> readWithTag(int peer) throws IOException {
    var request = beginRead(peer);
    await(request);
    return answer(request).orElseThrow();
  }

  /// Write and wait for a majority to acknowledge this request.
  ///
  /// @param peer writer
  /// @param value new name
  /// @return the completed write
  /// @throws PendingException if the write may take effect and the network is empty
  /// @throws IOException if a disk fails
  public WriteReceipt write(int peer, T value) throws IOException {
    var request = beginWrite(peer, value);
    await(request);
    return receipt(request).orElseThrow();
  }

  private void await(Request request) throws IOException {
    while (!answers.containsKey(request) && !receipts.containsKey(request)) {
      if (!deliverNext()) {
        throw new PendingException(request);
      }
    }
  }

  /// Start a read without advancing the network.
  ///
  /// @param peer caller
  /// @return the number to look up with [#answer]
  /// @throws IOException if the reservation fails
  public Request beginRead(int peer) throws IOException {
    var door = active(peer);
    busy = true;
    try {
      return start(peer, "read", door.beginRead());
    } finally {
      busy = false;
    }
  }

  /// Start a write without advancing the network.
  ///
  /// @param peer writer
  /// @param value new name
  /// @return the number to look up with [#receipt]
  /// @throws IOException if the reservation fails
  public Request beginWrite(int peer, T value) throws IOException {
    var door = active(peer);
    busy = true;
    try {
      return start(peer, "write", door.beginWrite(value));
    } finally {
      busy = false;
    }
  }

  private Request start(int peer, String operation, Step<T> step) {
    var request = step.started().orElseThrow();
    network.record(operation + " " + peer + " " + request.sequence());
    record(peer, step);
    return request;
  }

  private void record(int peer, Step<T> step) {
    step.read()
        .ifPresent(result -> {
          network.record("answer " + peer + " " + result.request().sequence());
          answers.put(result.request(), result);
        });
    step.written()
        .ifPresent(result -> {
          network.record("receipt " + peer + " " + result.request().sequence());
          receipts.put(result.request(), result);
        });

    for (var packet : step.outgoing()) {
      network.send(peer, packet.to(), packet::bytes);
    }
  }

  /// Look up a completed read in this run, including answers before a crash.
  ///
  /// @param request number returned by [#beginRead]
  /// @return the answer if the reader finished
  public Optional<ReadResult<T>> answer(Request request) {
    checkOpen();
    return Optional.ofNullable(answers.get(request));
  }

  /// Look up a completed write in this run. An unanswered write can still change the sign.
  ///
  /// @param request number returned by [#beginWrite]
  /// @return the receipt if the writer finished
  public Optional<WriteReceipt> receipt(Request request) {
    checkOpen();
    return Optional.ofNullable(receipts.get(request));
  }

  /// Resend a peer's current request to the missing servers.
  ///
  /// @param peer caller
  /// @throws IOException if the driver fails
  public void retry(int peer) throws IOException {
    var door = active(peer);
    network.record("retry " + peer);
    record(peer, door.retry());
  }

  /// Run one delivery. A packet from a stopped peer can still arrive.
  ///
  /// @return true if a packet left the queue, including a drop
  /// @throws IOException if the receiving peer cannot save a pair
  public boolean deliverNext() throws IOException {
    checkOpen();
    return network.deliverNext(running::containsKey, this::receive);
  }

  private void receive(int to, int sender, byte[] packet) throws IOException {
    var door = active(to);
    busy = true;
    try {
      record(to, door.receive(sender, packet));
    } finally {
      busy = false;
    }
  }

  /// Run the remaining deliveries and replies.
  ///
  /// @throws IOException if a receiving peer cannot save a pair
  public void drain() throws IOException {
    while (deliverNext()) {
      // A delivery can start another exchange.
    }
  }

  /// Give a copy of the next packet its own delivery time.
  public void duplicateNext() {
    checkOpen();
    network.duplicateNext();
  }

  /// Discard the next packet.
  public void dropNext() {
    checkOpen();
    network.dropNext();
  }

  /// Drop deliveries to and from this peer until [#healNetwork].
  ///
  /// @param peer endpoint to isolate
  public void isolate(int peer) {
    checkOpen();
    network.isolate(peer);
  }

  /// Reconnect all links. Use [#retry] to resend a pending request.
  public void healNetwork() {
    checkOpen();
    network.heal();
  }

  /// Discard a peer's pending call. Its disk and packets survive.
  ///
  /// @param peer running peer to stop
  public void crash(int peer) {
    active(peer).close();
    running.remove(peer);
    network.record("crash " + peer);
  }

  /// Reopen a crashed peer from its latest image.
  ///
  /// @param peer stopped peer to recover
  /// @throws IOException if the image cannot be read
  public void restart(int peer) throws IOException {
    checkOpen();
    if (running.containsKey(peer)) {
      throw new IllegalStateException("Peer already running");
    }

    busy = true;
    try {
      var value = codec.decode(initial.clone());
      running.put(peer, group.reopen(peer, disks.get(peer), value, codec));
      network.record("start " + peer);
    } finally {
      busy = false;
    }
  }

  /// Inspect local progress.
  ///
  /// @param peer running peer
  /// @return a snapshot of its disk tag and pending request
  public Status status(int peer) {
    return active(peer).status();
  }

  /// {@return seed, group and events through the last delivery}
  public List<String> trace() {
    checkOpen();
    return network.trace();
  }

  private Register<T> active(int peer) {
    checkOpen();
    var door = running.get(peer);
    if (door == null) {
      throw new IllegalStateException("Peer not running: " + peer);
    }
    return door;
  }

  private void checkOpen() {
    if (owner != Thread.currentThread() || busy || closed) {
      throw new IllegalStateException("Wrong thread, nested call or closed simulation");
    }
  }

  /// Close all peers on the opening thread.
  @Override
  public void close() {
    if (!closed) {
      checkOpen();
      running.values().forEach(Register::close);
      network.clear();
      closed = true;
    }
  }
}
