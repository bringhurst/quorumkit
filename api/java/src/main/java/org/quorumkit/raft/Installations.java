package org.quorumkit.raft;

import java.util.Optional;
import java.util.OptionalLong;
import org.jspecify.annotations.NullMarked;

/// Did the learner load the same image twice after losing a reply? A covered retry adds one offer.
/// The previous install still accounts for the log edit and activation. Each open starts with zero
/// counts. Interpret the counters as unsigned values.
///
/// @param offers checked remote offers including retries
/// @param imageBytes encoded bytes across offers, excluding route headers
/// @param refused offers declined by Raft
/// @param covered offers already covered by a commit
/// @param validated candidates decoded by this host
/// @param published remote images published on this open
/// @param ready installs queued for activation
/// @param activated installs activated by this host
/// @param reopened images activated from disk on reopen
/// @param latest most recent remote offer
/// @param outcome result of that offer
/// @param edit work on the last validated candidate
@NullMarked
public record Installations(
    long offers,
    long imageBytes,
    long refused,
    long covered,
    long validated,
    long published,
    long ready,
    long activated,
    long reopened,
    Optional<Diagnostics.Position> latest,
    Outcome outcome,
    Edit edit) {
  /// Latest remote offer. READY means the native driver queued activation.
  public enum Outcome {
    /// No checked offer on this open.
    NONE,
    /// Waiting for the application decoder.
    CHECKING,
    /// Raft declined the offer.
    REFUSED,
    /// The local commit already covers the cut.
    COVERED,
    /// Installation stopped before a reply was ready.
    FAILED,
    /// The driver queued the decoded state for activation.
    READY
  }

  /// Did the new image reach disk? UNCERTAIN requires a fresh open.
  public enum Publication {
    /// No write started.
    NOT_WRITTEN,
    /// The new image never reached the final name.
    UNCHANGED,
    /// Either image can survive. Stop and inspect the files.
    UNCERTAIN,
    /// The writer confirmed the new image.
    PUBLISHED
  }

  /// What Raft decided about entries above the cut.
  public enum Suffix {
    /// No log edit planned.
    UNDECIDED,
    /// Keep the entries above the matching cut.
    KEEP,
    /// Drop the old log before moving the base.
    DISCARD
  }

  /// Last completed native step. Check [Installations#activated()] for host completion.
  public enum Step {
    /// No completed step.
    NONE,
    /// Published the image.
    PUBLISHED,
    /// Removed the old log entries.
    TRUNCATED,
    /// Moved the first visible index past the cut.
    COMPACTED,
    /// The native load finished queueing the update.
    LOAD_RETURNED
  }

  /// Only a new validated candidate replaces this observation.
  ///
  /// @param publication result from the writer
  /// @param suffix decision at the log boundary
  /// @param through last completed step
  /// @param cut inclusive position of the edit
  /// @param firstIndex first visible index before the edit
  public record Edit(
      Publication publication,
      Suffix suffix,
      Step through,
      Optional<Diagnostics.Position> cut,
      OptionalLong firstIndex) {}

  static Installations empty() {
    var edit =
        new Edit(
            Publication.NOT_WRITTEN,
            Suffix.UNDECIDED,
            Step.NONE,
            Optional.empty(),
            OptionalLong.empty());
    return new Installations(0, 0, 0, 0, 0, 0, 0, 0, 0, Optional.empty(), Outcome.NONE, edit);
  }

  Installations loaded(boolean install) {
    // The native reply queues the load. Count only after Java switches the state.
    return new Installations(
        offers,
        imageBytes,
        refused,
        covered,
        validated,
        published,
        ready,
        install && activated != -1L ? activated + 1 : activated,
        install ? reopened : 1,
        latest,
        outcome,
        edit);
  }
}
