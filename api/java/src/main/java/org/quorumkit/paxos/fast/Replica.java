package org.quorumkit.paxos.fast;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.NativeHandle;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.paxos.LimitException;
import org.quorumkit.paxos.Step;
import org.quorumkit.paxos.Store;
import org.quorumkit.paxos.internal.DrawingHost;

/// Can B change its vote after hearing from a second applicant? Each voter saves the first proposal
/// it accepts in a fast round. A collision can leave both applicants waiting. Recover with a new
/// classic round. The result can still belong to the other applicant.
///
/// Drive the voter from one platform thread. Deliver every outgoing packet. Check [Step#applied]
/// after every event. Match the request before returning a receipt. Slot one is the only slot.
/// [Step#submittedSlot] stays zero. A failed save, decode or application closes the voter. Reopen
/// from disk and keep external effects safe to repeat.
///
/// @param <S> application state
/// @param <C> command type
/// @param <R> receipt type
@NullMarked
public final class Replica<S, C, R> implements AutoCloseable {
  // Operation numbers in api/java/native/paxos/fast/bridge.cpp.
  private static final int OPEN_FAST = 2;
  private static final int PROPOSE = 3;
  private static final int RECOVER = 4;
  private static final int RECEIVE = 5;
  private static final int RETRY = 6;

  private final DrawingHost<S, C, R, Status> host;

  Replica(FastPaxos group, int peer, Store store, StateMachine<S, C, R> machine, boolean create)
      throws IOException {
    if (peer < 0 || peer >= group.size()) {
      throw new IllegalArgumentException("Peer outside the Fast Paxos group");
    }

    host =
        new DrawingHost<>(
            group.group(),
            group.counts(),
            peer,
            store,
            machine,
            create,
            NativeHandle::fast,
            Replica::progress);
  }

  private static Status progress(ByteBuffer reply) {
    return new Status(
        reply.getLong(), reply.getLong(), reply.getLong(), reply.getLong(), reply.get() != 0);
  }

  /// {@return the promise, vote and local progress}
  public Status status() {
    return host.status();
  }

  /// {@return the state applied here, which may lag a decision}
  public S readLocal() {
    return host.readLocal();
  }

  /// Prepare a fast round. Earlier votes can force the coordinator to send a fixed command. A voter
  /// with a free invitation reports the round in [Status#open].
  ///
  /// @return prepares or the result of a local prepare
  /// @throws LimitException if no fresh fast round remains
  /// @throws IOException if saving the promise or vote failed
  public Step<C, R> openFast() throws IOException {
    return host.event(OPEN_FAST, 0, () -> new byte[0], host::finish);
  }

  /// Deliver an applicant's proposal to this voter. Send it separately to each voter. A command
  /// arriving before its invitation can be lost. Repeat it in the same round to try again.
  ///
  /// @param round fast round in the invitation for this drawing
  /// @param command applicant's proposal, up to 1,024 bytes
  /// @return packets and any new receipt, empty for a missed invitation or a conflicting vote
  /// @throws IllegalArgumentException for an oversized command
  /// @throws IOException if saving the vote failed
  public Step<C, R> propose(long round, C command) throws IOException {
    return host.event(PROPOSE, round, () -> host.encode(command), host::finish);
  }

  /// Start a new classic prepare here. The coordinator asks which command could have won even when
  /// every reply to the applicant went missing.
  ///
  /// @param command candidate if the prepare leaves the coordinator free to choose, up to 1,024
  ///   bytes
  /// @return packets and any new receipt
  /// @throws IllegalArgumentException for an oversized command
  /// @throws LimitException if no fresh classic round remains
  /// @throws IOException if saving the promise or vote failed
  public Step<C, R> recover(C command) throws IOException {
    return host.event(RECOVER, 0, () -> host.encode(command), host::finish);
  }

  /// Receive a packet from an authenticated voter. Drop damaged packets and unexpected senders.
  ///
  /// @param sender peer that sent the packet
  /// @param packet message bytes for this drawing
  /// @return packets and any new receipt
  /// @throws IOException if saving the promise or vote failed
  public Step<C, R> receive(int sender, byte[] packet) throws IOException {
    host.checkOpen();
    if (packet.length > DrawingHost.MAX_RECORD_BYTES) {
      return new Step<>(0, List.of(), List.of());
    }
    return host.event(RECEIVE, sender, () -> packet, host::finish);
  }

  /// Replace a stalled prepare with a fresh round of the same kind. Repeat an issued invitation or
  /// a saved vote. Use [#recover] after a collision.
  ///
  /// @return packets and any new receipt
  /// @throws LimitException if no fresh round remains
  /// @throws IOException if saving the promise or vote failed
  public Step<C, R> retry() throws IOException {
    return host.event(RETRY, 0, () -> new byte[0], host::finish);
  }

  /// Release the peer from its opening thread. The caller keeps the store.
  @Override
  public void close() {
    host.close();
  }
}
