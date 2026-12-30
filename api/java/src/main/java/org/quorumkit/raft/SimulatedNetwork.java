package org.quorumkit.raft;

import java.time.Duration;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionStage;
import org.jspecify.annotations.NullMarked;

/// What happens to fees while the printers wait for an election? Use [Simulation.Plan#openOn] to
/// run several Raft groups on one virtual clock. Every wait drives every group's timers and
/// packets. Each group has its own election and packet delay streams.
///
/// ```
/// var network = new SimulatedNetwork();
/// var fees = Simulation.group("fees").voters("a", "b", "c");
/// var receipts = Simulation.group("receipts").voters("a", "b", "c");
///
/// try (var book = fees.openOn(network, feeTotal);
///     var printers = receipts.openOn(network, printer)) {
///   printers.isolate("b");
///   network.advanceTime(Duration.ofSeconds(2));
///   book.awaitLeader().submit(3L);
/// }
/// ```
///
/// Run the network on the platform thread that created it. Close each group to release its routes
/// and disks. Closing the last group clears the event queue.
@NullMarked
public final class SimulatedNetwork {
  private record Route(String group, String peer) {}

  final Timeline clock = new Timeline();
  private final Map<Route, Transport.Receiver> routes = new HashMap<>();
  private int groups;

  /// Start at virtual time zero with no groups.
  ///
  /// @throws IllegalStateException if the caller is a virtual thread
  public SimulatedNetwork() {
    // The native queue belongs to one OS thread, even before the first group joins.
    if (Thread.currentThread().isVirtual()) {
      throw new IllegalStateException("Run a simulation on a platform thread");
    }
  }

  /// {@return milliseconds since this network started}
  public long nowMillis() {
    return clock.now();
  }

  /// Run all groups through the target time. Events at the same time run in scheduling order.
  ///
  /// @param elapsed amount to add to the clock, in whole milliseconds
  /// @throws IllegalArgumentException if the duration is shorter than a millisecond
  public void advanceTime(Duration elapsed) {
    clock.runUntil(Math.addExact(clock.now(), Raft.millis(elapsed)), () -> false);
  }

  Channel join(String group, long seed) {
    clock.checkBlocking();
    var channel = new Channel(group, seed);
    groups++;
    return channel;
  }

  // A channel lasts for the life of the group, including crashes and restarts of individual peers.
  final class Channel implements Transport {
    private final String name;
    private final long id;
    private final List<String> events = new ArrayList<>();
    private boolean closed;

    private Channel(String name, long seed) {
      this.name = name;
      id = clock.host().join(name, seed);
      events.add("seed " + seed);
    }

    void record(String event) {
      events.add(clock.now() + " " + event);
    }

    List<String> trace() {
      return List.copyOf(events);
    }

    long inFlight() {
      return clock.host().inFlight(id);
    }

    boolean isolated(String peer) {
      return clock.host().isolated(id, peer);
    }

    void isolate(String peer) {
      clock.host().isolate(id, peer);
      record("isolate " + peer);
    }

    void cut(String from, String to) {
      clock.host().cut(id, from, to);
      record("cut " + from + " " + to);
    }

    void heal() {
      clock.host().heal(id);
      record("heal");
    }

    @Override
    public Registration bind(String group, String peer, Transport.Receiver receiver) {
      var route = new Route(group, peer);
      if (!name.equals(group) || routes.putIfAbsent(route, receiver) != null) {
        throw new IllegalArgumentException("Invalid route: " + route);
      }

      return () -> routes.remove(route, receiver);
    }

    private void deliver(String from, String to, Runnable delivery) {
      if (closed) {
        return;
      }

      clock.send(
          id,
          from,
          to,
          dropped -> {
            // A group can close with a reply in flight. Its trace ends at close.
            if (closed) {
              return;
            }
            if (dropped) {
              record("drop " + from + " " + to);
              return;
            }

            record("deliver " + from + " " + to);
            delivery.run();
          });
    }

    @Override
    public CompletionStage<byte[]> send(String group, String from, String to, byte[] request) {
      if (!name.equals(group)) {
        throw new IllegalArgumentException("Wrong group: " + group);
      }

      var reply = new CompletableFuture<byte[]>();
      deliver(from, to, () -> receive(from, to, request, reply));
      return reply;
    }

    // Look up the destination on delivery. A packet can outlive either peer's process.
    private void receive(String from, String to, byte[] request, CompletableFuture<byte[]> reply) {
      var receiver = routes.get(new Route(name, to));
      if (receiver == null) {
        return;
      }

      receiver
          .receive(from, request)
          .whenComplete((value, failure) -> {
            if (failure == null) {
              deliver(to, from, () -> reply.complete(value));
            } else {
              deliver(to, from, () -> reply.completeExceptionally(failure));
            }
          });
    }

    void leave() {
      clock.checkBlocking();
      if (closed) {
        return;
      }

      clock.host().leave(id);
      closed = true;
      groups--;
      if (groups == 0) {
        clock.shutdown();
      }
    }
  }
}
