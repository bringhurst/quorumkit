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
  Registration bind(String groupId, String localPeerId, Receiver receiver);

  /// Send a complete packet and return a stage that completes with the peer's reply.
  CompletionStage<byte[]> send(String groupId, String senderId, String recipientId, byte[] request);

  /// Pass the authenticated sender and the complete packet to the replica owner.
  @FunctionalInterface
  interface Receiver {
    CompletionStage<byte[]> receive(String authenticatedSenderId, byte[] request);
  }

  /// Closing this route stops new deliveries to this replica.
  @FunctionalInterface
  interface Registration extends AutoCloseable {
    @Override
    void close();
  }
}
