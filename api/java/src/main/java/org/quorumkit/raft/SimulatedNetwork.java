package org.quorumkit.raft;

import java.time.Duration;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.SplittableRandom;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionStage;
import org.jspecify.annotations.NullMarked;

/// What happens to orders while the printers wait for an election? Use [Simulation.Plan#openOn] to
/// run several Raft groups on one virtual clock. Every wait drives every group's timers and
/// packets. Each group has its own election and packet delay streams.
///
/// ```
/// var network = new SimulatedNetwork();
/// var orders = Simulation.group("orders").voters("a", "b", "c");
/// var receipts = Simulation.group("receipts").voters("a", "b", "c");
///
/// try (var sales = orders.openOn(network, till);
///     var printers = receipts.openOn(network, printer)) {
///   printers.isolate("b");
///   network.advanceTime(Duration.ofSeconds(2));
///   sales.awaitLeader().submit(order);
/// }
/// ```
///
/// Run the network on the platform thread that created it. Close each group to release its routes
/// and disks. Closing the last group clears the event queue.
@NullMarked
public final class SimulatedNetwork {
  private record Route(String group, String peer) {}

  private record Link(String from, String to) {}

  final Timeline clock = new Timeline();
  private final Map<Route, Transport.Receiver> routes = new HashMap<>();
  private final Set<String> groups = new HashSet<>();

  /// Start at virtual time zero with no groups.
  public SimulatedNetwork() {}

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
    if (!groups.add(group)) {
      throw new IllegalArgumentException("Group already open on this network: " + group);
    }

    return new Channel(group, seed);
  }

  // A channel lasts for the life of the group, including crashes and restarts of individual peers.
  final class Channel implements Transport {
    private final String name;
    private final SplittableRandom delays;
    private final Set<Link> cuts = new HashSet<>();
    private final Set<String> isolated = new HashSet<>();
    private final List<String> events = new ArrayList<>();
    private boolean closed;

    private Channel(String name, long seed) {
      this.name = name;
      delays = new SplittableRandom(seed).split();
      events.add("seed " + seed);
    }

    void record(String event) {
      events.add(clock.now() + " " + event);
    }

    List<String> trace() {
      return List.copyOf(events);
    }

    boolean isolated(String peer) {
      return isolated.contains(peer);
    }

    void isolate(String peer) {
      isolated.add(peer);
      record("isolate " + peer);
    }

    void cut(String from, String to) {
      cuts.add(new Link(from, to));
      record("cut " + from + " " + to);
    }

    void heal() {
      isolated.clear();
      cuts.clear();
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

    private boolean dropped(String from, String to) {
      if (closed) {
        return true;
      }

      if (isolated(from) || isolated(to) || cuts.contains(new Link(from, to))) {
        record("drop " + from + " " + to);
        return true;
      }

      return false;
    }

    private void deliver(String from, String to, Runnable delivery) {
      if (dropped(from, to)) {
        return;
      }

      clock.schedule(
          clock.now() + delays.nextInt(1, 15),
          () -> {
            if (!dropped(from, to)) {
              record("deliver " + from + " " + to);
              delivery.run();
            }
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
      closed = true;
      groups.remove(name);
      if (groups.isEmpty()) {
        clock.shutdown();
      }
    }
  }
}
