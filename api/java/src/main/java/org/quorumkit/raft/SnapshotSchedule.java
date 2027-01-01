package org.quorumkit.raft;

import java.util.Optional;
import java.util.OptionalLong;
import org.jspecify.annotations.NullMarked;

/// Is the next local capture waiting for an entry, an alarm or a space reading? The schedule
/// belongs to one open voter. Reading it cannot advance a timer or start a writer.
///
/// @param state current work on this open
/// @param last last completed check on this schedule, empty before the first result
/// @param nextMillis next check on the voter clock, empty without an alarm
@NullMarked
public record SnapshotSchedule(
    State state, Optional<SnapshotPool.Result> last, OptionalLong nextMillis) {
  /// What the owner needs before it can try another local save.
  public enum State {
    /// Manual capture only. This is the default on every open.
    OFF,
    /// Waiting for a new applied entry or a manual change of base.
    IDLE,
    /// One check is queued. A new entry can bring an age check forward.
    ARMED,
    /// Checking or writing the applied prefix on the voter thread.
    CHECKING,
    /// Refresh the volume allowance before another automatic attempt.
    NEED_SPACE,
    /// A codec, deadline or configuration check failed. Inspect the last save before restarting.
    PAUSED,
    /// The voter stopped. Check its diagnostics and latest save.
    STOPPED
  }
}
