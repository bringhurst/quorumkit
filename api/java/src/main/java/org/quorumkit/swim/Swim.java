package org.quorumkit.swim;

import com.google.errorprone.annotations.MustBeClosed;
import java.util.List;
import org.jspecify.annotations.NullMarked;

/// How long should A wait for C? With a direct wait of 3 ticks and a period of 10, A can ask
/// helpers at tick 3. A must hear back before tick 10. See SWIM §3.1. Build with `-Pswim=true`.
///
/// @param directWait positive ticks before asking for help
/// @param period ticks per probe, at least three times the direct wait
/// @param grace positive ticks from first suspicion to local expiry
/// @param copies maximum sends of each report, including lost packets
/// @param room report slots per packet, 0 through 64. Agree on this across all links.
@NullMarked
public record Swim(long directWait, long period, long grace, long copies, int room) {
  /// Start an observer on this platform thread. Read [Detector#lastStep] for the starting rows and
  /// timers. Use the same unit for every duration and clock reading.
  ///
  /// @param node fresh local node ID
  /// @param boot fresh boot number
  /// @param now current local time
  /// @param others up to 512 distinct remote nodes from trusted discovery
  /// @return a detector for this fixed list of nodes
  /// @throws IllegalArgumentException for invalid settings or peers
  /// @throws IllegalStateException on a virtual thread or with SWIM disabled
  /// @throws ArithmeticException if a starting timer would overflow
  @MustBeClosed
  public Detector open(long node, long boot, long now, List<Report> others) {
    if (directWait < 0 || period < 0 || grace < 0 || copies < 0 || room < 0) {
      throw new IllegalArgumentException("Use nonnegative SWIM settings");
    }

    return new Detector(this, node, boot, now, others);
  }
}
