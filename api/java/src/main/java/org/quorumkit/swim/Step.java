package org.quorumkit.swim;

import java.util.List;
import java.util.Optional;
import java.util.OptionalLong;
import org.jspecify.annotations.NullMarked;

/// What can A learn from an old reply? Check the changed rows even when the probe is still open.
/// Each step owns its data. Send or drop each packet once and replace the whole timer set.
///
/// @param incarnation local node's current incarnation
/// @param outgoing packets to send under the local node's identity
/// @param timers all active timers
/// @param changes all remote rows at open, then just the rows changed by this event
/// @param result probe completed by this event, if any
@NullMarked
public record Step(
    long incarnation,
    List<Packet> outgoing,
    List<Timer> timers,
    List<View> changes,
    Optional<Result> result) {
  /// Copy the lists for one event.
  ///
  /// @param incarnation local incarnation
  /// @param outgoing new packets
  /// @param timers complete schedule
  /// @param changes local observations
  /// @param result finished probe, if any
  public Step(
      long incarnation,
      List<Packet> outgoing,
      List<Timer> timers,
      List<View> changes,
      Optional<Result> result) {
    this.incarnation = incarnation;
    this.outgoing = List.copyOf(outgoing);
    this.timers = List.copyOf(timers);
    this.changes = List.copyOf(changes);
    this.result = result;
  }

  /// One packet for the next hop.
  public static final class Packet {
    private final long to;
    private final byte[] bytes;

    Packet(long to, byte[] bytes) {
      this.to = to;
      this.bytes = bytes.clone();
    }

    /// {@return the destination node ID}
    public long to() {
      return to;
    }

    /// {@return a copy of the complete datagram}
    public byte[] bytes() {
      return bytes.clone();
    }
  }

  /// Which wait ended?
  public enum Kind {
    /// Time to ask helpers.
    ASK,
    /// The probe period ended.
    DEADLINE,
    /// A suspicion reached the end of its grace period.
    EXPIRE
  }

  /// Keep the whole token. Two probes can have the same due time.
  ///
  /// @param kind purpose of the timer
  /// @param observer node that set the timer
  /// @param subject node under watch
  /// @param boot observer's boot number for a probe, zero for a suspicion
  /// @param sequence probe number, zero for a suspicion
  /// @param incarnation suspected incarnation, zero for a probe
  /// @param due time on the observer's clock
  public record Timer(
      Kind kind,
      long observer,
      long subject,
      long boot,
      long sequence,
      long incarnation,
      long due) {}

  /// One local observation. Only the report travels in gossip.
  ///
  /// @param observer node that installed the report
  /// @param report subject, incarnation and health
  /// @param observedAt time on the observer's clock
  public record View(long observer, Report report, long observedAt) {}

  /// How did the probe end?
  public enum Outcome {
    /// No answer arrived in time.
    MISSED,
    /// The subject answered directly.
    DIRECT,
    /// A helper passed the answer back.
    RELAYED
  }

  /// One finished probe. Compare the deadline with the time the observer processed the event.
  ///
  /// @param outcome how the probe ended
  /// @param observer node that started the probe
  /// @param subject node under watch
  /// @param boot observer's boot number
  /// @param sequence probe number in that boot
  /// @param incarnation subject's incarnation at probe start
  /// @param started start time
  /// @param deadline time the probe was due to end
  /// @param observedAt actual finish time on the observer's clock
  /// @param via helper ID for a relayed answer, empty for a direct answer or miss
  public record Result(
      Outcome outcome,
      long observer,
      long subject,
      long boot,
      long sequence,
      long incarnation,
      long started,
      long deadline,
      long observedAt,
      OptionalLong via) {}
}
