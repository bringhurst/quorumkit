package org.quorumkit.transport;

import java.nio.file.Path;
import java.time.Duration;
import java.util.concurrent.CompletableFuture;
import org.jspecify.annotations.NullMarked;

/// How does a reply get home? Each message carries a group and a destination. The network checks
/// who sent it. A reply takes another trip through [#send]. Packets can disappear or arrive late.
///
/// Give each group a unique name across all users of this transport. Peer 0 can serve both the sign
/// and the till. A client owns only its registration. Calls may come from several threads. Return
/// promptly. Drop a packet on congestion or loss of connectivity. Each protocol decides which
/// packets to retry.
@NullMarked
public interface Transport {
  /// Connect one numbered peer over mutual TLS. Write each peer number in decimal in the roster,
  /// starting at `0`. The listener acknowledges queue admission with an empty transport reply.
  /// Protocol replies travel as separate packets.
  ///
  /// @param directory directory with the roster, certificates and local key for [Tls]
  /// @param timeout time per exchange, in whole milliseconds from 1 to 60000
  /// @return a transport for one local route at a time
  /// @throws IllegalArgumentException for an invalid path or timeout
  static Transport tls(Path directory, Duration timeout) {
    var link = new Tls(directory, timeout);

    return new Transport() {
      @Override
      public Registration bind(String group, int peer, Receiver receiver) {
        if (peer < 0) {
          throw new IllegalArgumentException("Negative TLS peer number");
        }

        return link.bind(
            group,
            Integer.toString(peer),
            (sender, packet) -> {
              int number = Integer.parseInt(sender);
              if (number < 0
                  || !Integer.toString(number).equals(sender)
                  || !receiver.receive(number, packet)) {
                return CompletableFuture.failedFuture(
                    new IllegalArgumentException("Packet refused"));
              }
              return CompletableFuture.completedFuture(new byte[0]);
            });
      }

      @Override
      public void send(String group, int sender, int destination, byte[] packet) {
        if (destination >= 0) {
          link.send(group, Integer.toString(sender), Integer.toString(destination), packet);
        }
      }
    };
  }

  /// Reserve one local route. Reject an existing owner.
  ///
  /// @param group name of the group that owns this route
  /// @param peer local identity in this group
  /// @param receiver destination for packets from authenticated peers
  /// @return registration to close when the peer stops
  Registration bind(String group, int peer, Receiver receiver);

  /// Try to send one packet. Establish the sender's identity at the destination.
  ///
  /// @param group group of both peers
  /// @param sender local identity
  /// @param destination receiving peer
  /// @param packet owned bytes the transport may keep
  void send(String group, int sender, int destination, byte[] packet);

  /// One endpoint. The transport can call it from any thread.
  @FunctionalInterface
  interface Receiver {
    /// Offer a packet to the peer's queue. The transport can reuse the array on return.
    ///
    /// @param sender identity established by the transport
    /// @param packet bytes for this group
    /// @return true if queued, false if dropped
    boolean receive(int sender, byte[] packet);
  }

  /// The right to receive at one address.
  @FunctionalInterface
  interface Registration extends AutoCloseable {
    /// Stop routing new messages to this peer. Leave the other addresses alone.
    @Override
    void close();
  }
}
