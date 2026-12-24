package org.quorumkit.raft;

import com.google.errorprone.annotations.InlineMe;
import java.util.Objects;
import java.util.Optional;
import java.util.function.BiFunction;
import org.jspecify.annotations.NullMarked;

/// Give every peer the same starting state and the same rule for a command. A rename can return the
/// previous name while saving the new one:
///
/// ```
/// var moonNames =
///     StateMachine.returningCustomResult(
///         "Moon", Codec.utf8(), (previousName, newName) -> new Transition<>(newName, previousName));
///
/// // The sign changes to Steve. Ada takes the old name home on her receipt.
/// var rename = moonNames.apply(moonNames.initialState(), "Steve");
/// IO.println(rename.state()); // Steve
/// IO.println(rename.result()); // Moon
/// ```
///
/// The driver may replay a command during recovery. Keep state, commands and results immutable. Put
/// clocks and generated IDs in the command. Run external effects outside the transition. A
/// transition runs on the replica's event thread. Calling a blocking operation on that replica,
/// including `close`, throws [IllegalStateException]. An uncaught exception stops it.
///
/// @param <S> state visible to readers
/// @param <C> command written to the log
/// @param <R> result returned to the caller who submitted the command
@NullMarked
public final class StateMachine<S, C, R> {
  private final S initial;
  private final Codec<C> commands;
  private final BiFunction<S, C, Transition<S, R>> step;
  private final Optional<Codec<S>> snapshots;

  private StateMachine(
      S initial,
      Codec<C> commands,
      BiFunction<S, C, Transition<S, R>> step,
      Optional<Codec<S>> snapshots) {
    this.initial = Objects.requireNonNull(initial);
    this.commands = Objects.requireNonNull(commands);
    this.step = Objects.requireNonNull(step);
    this.snapshots = snapshots;
  }

  /// Return the new state as the receipt for each command.
  public static <S, C> StateMachine<S, C, S> returningNewState(
      S initialState, Codec<C> commandCodec, BiFunction<S, C, S> applyCommand) {
    Objects.requireNonNull(applyCommand);

    return returningCustomResult(
        initialState,
        commandCodec,
        (state, command) -> {
          S newState = applyCommand.apply(state, command);
          return new Transition<>(newState, newState);
        });
  }

  /// Separate the state kept for the next command from the result sent to the caller.
  public static <S, C, R> StateMachine<S, C, R> returningCustomResult(
      S initialState, Codec<C> commandCodec, BiFunction<S, C, Transition<S, R>> applyCommand) {
    return new StateMachine<>(initialState, commandCodec, applyCommand, Optional.empty());
  }

  /// @deprecated Use [#returningNewState].
  @InlineMe(
      replacement = "StateMachine.returningNewState(initialState, commandCodec, applyCommand)",
      imports = "org.quorumkit.raft.StateMachine")
  @Deprecated
  public static <S, C> StateMachine<S, C, S> of(
      S initialState, Codec<C> commandCodec, BiFunction<S, C, S> applyCommand) {
    return returningNewState(initialState, commandCodec, applyCommand);
  }

  /// @deprecated Use [#returningCustomResult].
  @InlineMe(
      replacement = "StateMachine.returningCustomResult(initialState, commandCodec, applyCommand)",
      imports = "org.quorumkit.raft.StateMachine")
  @Deprecated
  public static <S, C, R> StateMachine<S, C, R> withResults(
      S initialState, Codec<C> commandCodec, BiFunction<S, C, Transition<S, R>> applyCommand) {
    return returningCustomResult(initialState, commandCodec, applyCommand);
  }

  /// Teach each peer how to save and restore state before enabling [Replica#saveSnapshot()].
  public StateMachine<S, C, R> snapshotsWith(Codec<S> snapshotCodec) {
    return new StateMachine<>(initial, commands, step, Optional.of(snapshotCodec));
  }

  /// The state before the first command or snapshot.
  public S initialState() {
    return initial;
  }

  /// Run one step in a unit test. This needs only Java.
  public Transition<S, R> apply(S state, C command) {
    return Objects.requireNonNull(step.apply(state, command));
  }

  Codec<C> commands() {
    return commands;
  }

  Optional<Codec<S>> snapshots() {
    return snapshots;
  }
}
