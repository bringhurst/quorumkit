package org.quorumkit.registry;

import java.util.concurrent.ConcurrentHashMap;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.transport.Transport;

/// Peer zero answers for the board and for the fee book. Which one gets this packet? Route by both
/// group and peer. This example trusts callers in one process. A network crossing a machine
/// boundary must authenticate the sender.
@NullMarked
public final class RegistryNetwork implements Transport {
  private record Address(String group, int peer) {}

  private final ConcurrentHashMap<Address, Receiver> routes = new ConcurrentHashMap<>();

  @Override
  public Registration bind(String group, int peer, Receiver receiver) {
    var address = new Address(group, peer);
    if (routes.putIfAbsent(address, receiver) != null) {
      throw new IllegalStateException("Address in use");
    }

    // A late close must leave the next owner of this address alone.
    return () -> routes.remove(address, receiver);
  }

  @Override
  public void send(String group, int sender, int destination, byte[] packet) {
    var receiver = routes.get(new Address(group, destination));
    if (receiver != null) {
      receiver.receive(sender, packet);
    }
  }
}
