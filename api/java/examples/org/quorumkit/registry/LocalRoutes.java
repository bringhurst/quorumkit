package org.quorumkit.registry;

import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionStage;
import java.util.concurrent.ConcurrentHashMap;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.raft.Transport;
import org.quorumkit.raft.Transport.Receiver;

/// How does B know a packet came from A? The launcher gives each replica a private link in one
/// trusted JVM. Use the sender on that link for every delivery. A link goes quiet when its replica
/// closes. A new replica can then bind the same address.
@NullMarked
public final class LocalRoutes {
  private record Address(String group, String peer) {}

  // Each bind gets its own registration, even when a peer reuses its link and receiver.
  private static final class Route {
    final Transport link;
    final Receiver receiver;

    Route(Transport link, Receiver receiver) {
      this.link = link;
      this.receiver = receiver;
    }
  }

  private final ConcurrentHashMap<Address, Route> routes = new ConcurrentHashMap<>();

  public Transport link(String group, String peer) {
    var local = new Address(group, peer);

    return new Transport() {
      private void check(String name, String sender) {
        if (!local.equals(new Address(name, sender))) {
          throw new IllegalArgumentException("Link belongs to " + local);
        }
      }

      @Override
      public Registration bind(String name, String sender, Receiver receiver) {
        check(name, sender);

        var route = new Route(this, receiver);
        if (routes.putIfAbsent(local, route) != null) {
          throw new IllegalStateException("Address in use: " + local);
        }

        return () -> routes.remove(local, route);
      }

      @Override
      public CompletionStage<byte[]> send(String name, String from, String to, byte[] request) {
        check(name, from);

        var source = routes.get(local);
        var target = routes.get(new Address(group, to));
        if (source == null || source.link != this || target == null) {
          return CompletableFuture.failedFuture(new IllegalStateException("Peer offline"));
        }

        return target.receiver.receive(peer, request);
      }
    };
  }
}
