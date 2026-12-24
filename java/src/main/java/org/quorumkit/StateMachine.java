package org.quorumkit;

import java.util.Objects;
import java.util.Optional;
import java.util.function.BiFunction;
import org.jspecify.annotations.NullMarked;

/// Give every peer the same starting state and the same rule for a command. A rename can return the
/// previous name while saving the new one:
///
/// ```
/// var shop =
///     StateMachine.withResults(
///         "Moon", Codec.utf8(), (before, name) -> new Transition<>(name, before));
/// var order = shop.apply(shop.initialState(), "Steve");
/// // order.result() is "Moon" and order.state() is "Steve".
/// ```
///
/// The driver may replay a command during recovery. Keep state, commands and results immutable. Put
/// clocks and generated IDs in the command. Run external effects outside the transition. A
/// transition runs on the replica's event thread. Calling a blocking operation on that replica,
/// including `close`, throws [IllegalStateException]. An uncaught exception stops it.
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
  public static <S, C> StateMachine<S, C, S> of(
      S initial, Codec<C> commands, BiFunction<S, C, S> step) {
    Objects.requireNonNull(step);

    return withResults(
        initial,
        commands,
        (state, command) -> {
          S next = step.apply(state, command);
          return new Transition<>(next, next);
        });
  }

  /// Separate the state kept for the next command from the result sent to the caller.
  public static <S, C, R> StateMachine<S, C, R> withResults(
      S initial, Codec<C> commands, BiFunction<S, C, Transition<S, R>> step) {
    return new StateMachine<>(initial, commands, step, Optional.empty());
  }

  /// Teach each peer how to save and restore state before enabling [Replica#snapshot()].
  public StateMachine<S, C, R> snapshotsWith(Codec<S> codec) {
    return new StateMachine<>(initial, commands, step, Optional.of(codec));
  }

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
