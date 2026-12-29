package org.quorumkit.paxos;

import java.time.Duration;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// Can C ask B for a promise while A fills B's inbox with commands? The peer leaves room for a
/// takeover. Each queue counts bytes and packets since this client opened. The observation has no
/// bearing on who can lead or how fresh a read might be.
///
/// @param slots accepts, decisions and their replies
/// @param recovery prepares, promises, preemptions, gap requests and transfer traffic
@NullMarked
public record InboxStatus(Queue slots, Queue recovery) {
  /// One local queue. A slow disk or application can delay the next removal. Measure each break
  /// from the first refusal for lack of room until this queue next releases a packet to the peer.
  ///
  /// @param packets packets waiting for the owner thread
  /// @param bytes encoded bytes in those packets
  /// @param peakPackets greatest number of waiting packets
  /// @param peakBytes greatest number of waiting bytes
  /// @param refused packets dropped for lack of room
  /// @param lastResume duration of the last completed break, empty before the first one
  @NullMarked
  public record Queue(
      int packets,
      int bytes,
      int peakPackets,
      int peakBytes,
      long refused,
      Optional<Duration> lastResume) {}
}
