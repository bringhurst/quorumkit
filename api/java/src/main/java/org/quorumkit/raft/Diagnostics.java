package org.quorumkit.raft;

import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// Did B load the snapshot it published? Compare [#lastRestore()] with the log base. A later
/// command can advance [#lastUpdate()] again. A failed save can leave disk ahead of this view.
///
/// @param stopped whether the owner has stopped
/// @param needsDrain whether the owner still had work to finish
/// @param log last complete driver observation during this open
/// @param image image being checked or activated, including the step that failed
/// @param lastRestore last snapshot activated during this open
/// @param lastUpdate last command or snapshot the application finished during this open
@NullMarked
public record Diagnostics(
    boolean stopped,
    boolean needsDrain,
    LogProgress log,
    Optional<Image> image,
    Optional<CommitPosition> lastRestore,
    Optional<CommitPosition> lastUpdate) {

  /// An address in this voter's log. The entry at the tip can still be overwritten.
  ///
  /// @param term term that wrote the entry
  /// @param index one-based index including the entry
  public record Position(long term, long index) {}

  /// The driver can apply a no-op without invoking the application.
  ///
  /// @param snapshot published base if present
  /// @param tip last entry known to the driver
  /// @param committed last known commit index
  /// @param applied driver cursor, including commands still waiting on the host
  public record LogProgress(
      Optional<Position> snapshot, Optional<Position> tip, long committed, long applied) {
    /// {@return the first visible suffix position, even for an empty suffix}
    public long firstIndex() {
      return snapshot.map(position -> Math.incrementExact(position.index())).orElse(1L);
    }
  }

  /// Work on the private candidate.
  public enum Step {
    /// Waiting for the application decoder.
    CHECK,
    /// Waiting for the host to switch to the decoded state.
    ACTIVATE,
    /// Native recovery or installation failed after decoding.
    FAILED
  }

  /// The candidate belongs to one event. A restart can offer the same position again.
  ///
  /// @param position inclusive cut in this group
  /// @param install true for an incoming transfer, false when reopening a saved file
  /// @param step work waiting or failed
  public record Image(Position position, boolean install, Step step) {}

  static Diagnostics opened(LogProgress log) {
    return new Diagnostics(
        /* stopped= */ false,
        /* needsDrain= */ false,
        log,
        Optional.empty(),
        Optional.empty(),
        Optional.empty());
  }

  Diagnostics preparing(Image candidate) {
    return applying(log, Optional.of(candidate));
  }

  Diagnostics applying(LogProgress current, Optional<Image> candidate) {
    return new Diagnostics(
        stopped, /* needsDrain= */ true, current, candidate, lastRestore, lastUpdate);
  }

  Diagnostics applied(CommitPosition position, boolean restore) {
    var update = Optional.of(position);
    return new Diagnostics(
        stopped, needsDrain, log, Optional.empty(), restore ? update : lastRestore, update);
  }

  Diagnostics drained(LogProgress current) {
    return new Diagnostics(
        stopped, /* needsDrain= */ false, current, Optional.empty(), lastRestore, lastUpdate);
  }

  Diagnostics stop() {
    return new Diagnostics(/* stopped= */ true, needsDrain, log, image, lastRestore, lastUpdate);
  }
}
