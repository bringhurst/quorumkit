package org.quorumkit.raft;

import java.util.concurrent.CompletionStage;
import org.jspecify.annotations.NullMarked;

/// Connect replica owners with authenticated request and reply calls. Register each group and peer
/// once. Deliver the caller's authenticated identity to the receiver. The adapter checks it against
/// the packet before it changes a term or appends an entry.
///
/// Return promptly from both calls. Complete a failed exchange exceptionally. A late reply is safe
/// to discard. The replica owns its registration and the application owns the transport.
@NullMarked
public interface Transport {
  /// Register the receiver for one local route until the registration closes.
  ///
  /// @param groupId group that owns the route
  /// @param localPeerId destination peer within that group
  /// @param receiver handler for incoming requests on this route
  /// @return a registration the replica closes when it stops
  Registration bind(String groupId, String localPeerId, Receiver receiver);

  /// Send a complete packet and return a stage that completes with the peer's reply.
  ///
  /// @param groupId group shared by the two peers
  /// @param senderId local peer whose identity the transport must establish
  /// @param recipientId destination in this group
  /// @param request opaque bytes for one exchange
  /// @return a stage with the matching reply, completed exceptionally on delivery failure
  CompletionStage<byte[]> send(String groupId, String senderId, String recipientId, byte[] request);

  /// Pass the authenticated sender and the complete packet to the replica owner.
  @FunctionalInterface
  interface Receiver {
    /// Deliver a packet to the bound peer. Take the sender ID from the authenticated connection.
    /// The peer checks it against the name inside the request.
    ///
    /// @param authenticatedSenderId remote identity established by the transport
    /// @param request complete packet from that sender
    /// @return a stage for the reply, completed exceptionally if the peer refuses the packet
    CompletionStage<byte[]> receive(String authenticatedSenderId, byte[] request);
  }

  /// Closing this route stops new deliveries to this replica.
  @FunctionalInterface
  interface Registration extends AutoCloseable {
    /// Remove this route without closing the transport shared by other peers.
    @Override
    void close();
  }
}
