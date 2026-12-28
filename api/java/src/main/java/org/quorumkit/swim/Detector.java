package org.quorumkit.swim;

import java.util.List;
import org.jspecify.annotations.NullMarked;

/// Can A use a reply from the last probe? Deliver it with [#receive]. A can learn new reports from
/// it. The current probe keeps its timer. See SWIM §§3.1 and 4.
///
/// Open, use and close this detector on one platform thread. Give each event the current time from
/// one monotone clock. Invalid inputs throw [IllegalArgumentException] and leave the last step
/// intact. Stop on [ArithmeticException] for clock or counter exhaustion. Use after close or from
/// another thread throws [IllegalStateException].
@NullMarked
public final class Detector implements AutoCloseable {
  private final Thread owner = Thread.currentThread();
  private final NativeSwim peer;
  private boolean closed;

  Detector(Swim settings, long node, long boot, long now, List<Report> others) {
    if (owner.isVirtual()) {
      throw new IllegalStateException("Open the detector on a platform thread");
    }

    peer = new NativeSwim(settings, node, boot, now, others);
  }

  /// Start one probe per period. Choose distinct live or suspected nodes for all roles.
  ///
  /// @param now current local time
  /// @param subject node to check
  /// @param helpers up to 16 peers to ask if the direct ping gets no reply
  /// @return the ping and the new schedule
  public Step probe(long now, long subject, long... helpers) {
    checkOpen();
    return peer.probe(now, subject, helpers);
  }

  /// Deliver a packet after checking the sender's identity and the integrity of the whole packet.
  ///
  /// @param now current local time
  /// @param sender authenticated sender on this hop
  /// @param bytes complete datagram, up to 1143 bytes
  /// @return any reply, changed rows, current timers and probe result
  public Step receive(long now, long sender, byte[] bytes) {
    checkOpen();
    return peer.receive(now, sender, bytes);
  }

  /// Give a timer back to the observer that set it. An old timer can outlive its probe.
  ///
  /// @param now time the host ran the timer, including any delay
  /// @param timer original token from [Step#timers]
  /// @return any new packets, changed rows, current timers and probe result
  public Step timeout(long now, Step.Timer timer) {
    checkOpen();
    return peer.timeout(now, timer);
  }

  /// Pass a report from trusted discovery.
  ///
  /// @param now current local time
  /// @param report update about a remote node on the starting list
  /// @return the new schedule and any changed row
  public Step notice(long now, Report report) {
    checkOpen();
    return peer.notice(now, report);
  }

  /// Read the starting rows and timers or copy the last successful step again. Send each packet
  /// once.
  ///
  /// @return a snapshot that stays valid after the detector closes
  public Step lastStep() {
    checkOpen();
    return peer.lastStep();
  }

  private void checkThread() {
    if (owner != Thread.currentThread()) {
      throw new IllegalStateException("Use the detector on its opening thread");
    }
  }

  private void checkOpen() {
    checkThread();

    if (closed) {
      throw new IllegalStateException("Detector closed");
    }
  }

  /// Release this observer. On orderly departure, publish [Report.Health#LEFT] at the current local
  /// incarnation through trusted discovery before closing.
  @Override
  public void close() {
    checkThread();

    if (!closed) {
      peer.close();
      closed = true;
    }
  }
}
