package org.quorumkit.machine;

import java.util.Objects;
import java.util.Optional;
import java.util.function.BiFunction;
import org.jspecify.annotations.NullMarked;

/// Give every peer the same starting state and the same rule for a command. A rename can return the
/// previous name while saving the new one:
///
/// ```
/// var registryNames =
///     StateMachine.returningCustomResult(
///         "Dave", Codec.utf8(), (previousName, newName) -> new Transition<>(newName, previousName));
///
/// // File 1042 now says Steve. The receipt names Dave as the previous entry.
/// var rename = registryNames.apply(registryNames.initialState(), "Steve");
/// IO.println(rename.state()); // Steve
/// IO.println(rename.result()); // Dave
/// ```
///
/// The driver may replay a command during recovery. Keep state, commands and results immutable. Put
/// clocks and generated IDs in the command. Run external effects outside the transition. Apply each
/// command on the replica's event thread. A transition must finish before the replica can handle
/// another event. An uncaught exception stops it.
///
/// @param <S> state visible to readers
/// @param <C> command written to the log
/// @param <R> result returned to the caller who submitted the command
@NullMarked
public final class StateMachine<S, C, R> {
  private final S initial;
  private final Codec<C> commands;
  private final BiFunction<S, C, Transition<S, R>> step;

  private record Snapshot<S>(String format, Codec<S> codec) {}

  private final Optional<Snapshot<S>> snapshot;

  private StateMachine(
      S initial,
      Codec<C> commands,
      BiFunction<S, C, Transition<S, R>> step,
      Optional<Snapshot<S>> snapshot) {
    this.initial = Objects.requireNonNull(initial);
    this.commands = Objects.requireNonNull(commands);
    this.step = Objects.requireNonNull(step);
    this.snapshot = snapshot;
  }

  /// Return the new state as the receipt for each command.
  ///
  /// @param <S> state and result type
  /// @param <C> command type
  /// @param initialState state before any command has run
  /// @param commandCodec format all voters use to store and replay commands
  /// @param applyCommand compute the next state from the current state and one command
  /// @return a machine that gives the caller the state it just published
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
  ///
  /// @param <S> state visible to readers
  /// @param <C> command written to the log
  /// @param <R> result of applying one command
  /// @param initialState state before any command has run
  /// @param commandCodec format all voters use to store and replay commands
  /// @param applyCommand compute the next state and the caller's answer in one step
  /// @return a machine whose receipts come from [Transition#result()]
  public static <S, C, R> StateMachine<S, C, R> returningCustomResult(
      S initialState, Codec<C> commandCodec, BiFunction<S, C, Transition<S, R>> applyCommand) {
    return new StateMachine<>(initialState, commandCodec, applyCommand, Optional.empty());
  }

  /// Teach a driver that supports snapshots how to save and restore state.
  ///
  /// @param format stable name for the state encoding and retry rules, such as `fees/1`
  /// @param snapshotCodec format for the entire state at an applied index
  /// @return a machine with the same transition and snapshot support
  public StateMachine<S, C, R> snapshotsWith(String format, Codec<S> snapshotCodec) {
    var saved =
        new Snapshot<>(Objects.requireNonNull(format), Objects.requireNonNull(snapshotCodec));
    return new StateMachine<>(initial, commands, step, Optional.of(saved));
  }

  /// {@return the starting state used when the replica has no snapshot}
  public S initialState() {
    return initial;
  }

  /// Run one step in a unit test. This needs only Java.
  ///
  /// @param state state before the step
  /// @param command command to apply once
  /// @return the next state and the result, without opening a replica
  public Transition<S, R> apply(S state, C command) {
    return Objects.requireNonNull(step.apply(state, command));
  }

  /// {@return the codec each driver uses to store and replay commands}
  public Codec<C> commands() {
    return commands;
  }

  /// {@return the state codec, or an empty result when snapshots are disabled}
  public Optional<Codec<S>> snapshots() {
    return snapshot.map(Snapshot::codec);
  }

  /// {@return the state format name, empty when snapshots are disabled}
  public Optional<String> snapshotFormat() {
    return snapshot.map(Snapshot::format);
  }
}
