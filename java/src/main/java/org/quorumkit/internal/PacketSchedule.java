package org.quorumkit.internal;

import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.List;
import java.util.PriorityQueue;
import java.util.SplittableRandom;
import java.util.function.IntPredicate;
import java.util.function.Supplier;
import org.jspecify.annotations.NullMarked;

/// Can a reply arrive after the sender crashes? A packet in flight belongs to the network. Test
/// connectivity and the destination when its clock ticks. Break ties in send order.
@NullMarked
public final class PacketSchedule {
  private record Delivery(long time, long sequence, int sender, int to, Supplier<byte[]> packet) {}

  /// Pass a packet to the driver on the simulation thread.
  @FunctionalInterface
  public interface Receiver {
    /// Run one delivery.
    ///
    /// @param to running destination
    /// @param sender original sender
    /// @param packet owned body
    /// @throws IOException on driver failure
    void receive(int to, int sender, byte[] packet) throws IOException;
  }

  private final SplittableRandom delays;
  private final boolean[] isolated;
  private final PriorityQueue<Delivery> queue =
      new PriorityQueue<>(
          Comparator.comparingLong(Delivery::time).thenComparingLong(Delivery::sequence));
  private final List<String> events = new ArrayList<>();
  private long now;
  private long next;

  /// Start a private clock and delay stream.
  ///
  /// @param size number of endpoints
  /// @param seed seed for delivery delays
  /// @param group group description for replay
  public PacketSchedule(int size, long seed, String group) {
    delays = new SplittableRandom(seed);
    isolated = new boolean[size];
    events.add("seed " + seed + " " + group);
  }

  /// Record a host action at the current time.
  ///
  /// @param event description without application bytes
  public void record(String event) {
    events.add(now + " " + event);
  }

  /// Schedule one delivery in one to twelve ticks.
  ///
  /// @param sender peer that generated the packet
  /// @param to destination peer
  /// @param packet a fresh copy of an immutable body on each delivery
  public void send(int sender, int to, Supplier<byte[]> packet) {
    long time = now + delays.nextLong(1, 13);
    record("send " + next + " " + sender + " -> " + to + " at " + time);
    queue.add(new Delivery(time, next++, sender, to, packet));
  }

  /// Give a copy of the next packet its own delay.
  public void duplicateNext() {
    var first = queue.element();
    record("duplicate " + first.sequence());
    send(first.sender(), first.to(), first.packet());
  }

  /// Discard the earliest packet.
  public void dropNext() {
    record("drop " + queue.remove().sequence());
  }

  /// Run the earliest delivery or drop it if the link is down.
  ///
  /// @param online test whether a peer is running
  /// @param receiver driver for a live endpoint
  /// @return true if a packet left the queue
  /// @throws IOException if the driver failed
  public boolean deliverNext(IntPredicate online, Receiver receiver) throws IOException {
    var first = queue.poll();
    if (first == null) {
      return false;
    }

    now = first.time();
    if (!online.test(first.to()) || isolated[first.sender()] || isolated[first.to()]) {
      record("drop " + first.sequence());
    } else {
      record("deliver " + first.sequence());
      receiver.receive(first.to(), first.sender(), first.packet().get());
    }
    return true;
  }

  /// Cut all links to one endpoint.
  ///
  /// @param peer endpoint to isolate
  public void isolate(int peer) {
    isolated[peer] = true;
    record("isolate " + peer);
  }

  /// Reconnect every endpoint.
  public void heal() {
    Arrays.fill(isolated, /* val= */ false);
    record("heal");
  }

  /// {@return a snapshot of host actions and packet events}
  public List<String> trace() {
    return List.copyOf(events);
  }

  /// Drop all queued packets at shutdown.
  public void clear() {
    queue.clear();
  }
}
