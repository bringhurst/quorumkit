package org.quorumkit.machine;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;

@NullMarked
class StateMachineTest {
  record Rename(String name) {}

  @Test
  void receiptNamesThePreviousEntry() {
    var codec = Codec.utf8().map(Rename::new, Rename::name);
    var registry =
        StateMachine.returningCustomResult(
            "Dave", codec, (before, edit) -> new Transition<>(edit.name(), before));

    var command = codec.decode(codec.encode(new Rename("鵝")));
    var changed = registry.apply(registry.initialState(), command);

    assertEquals("鵝", changed.state());
    assertEquals("Dave", changed.result());
  }

  @Test
  void counterReturnsUpdatedState() {
    var counter = StateMachine.returningNewState(0L, Codec.int64(), Long::sum);
    var step = counter.apply(1L, 2L);

    assertEquals(3L, step.result());
    assertEquals(step.result(), step.state());
    assertEquals(Long.MIN_VALUE, Codec.int64().decode(Codec.int64().encode(Long.MIN_VALUE)));
    assertThrows(IllegalArgumentException.class, () -> Codec.int64().decode(new byte[9]));
  }
}
