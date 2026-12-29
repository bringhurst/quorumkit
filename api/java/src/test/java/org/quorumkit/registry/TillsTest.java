package org.quorumkit.registry;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.machine.Transition;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.raft.Simulation;

@NullMarked
class TillsTest {
  @Test
  void bothLogsPrintThePreviousNameForEachCorrection() throws IOException, InterruptedException {
    var sign =
        StateMachine.returningCustomResult(
            "Dave", Codec.utf8(), (before, after) -> new Transition<>(after, before));
    var front = Simulation.group("front").voters("a", "b", "c").seed(42);
    var back = Paxos.majority("back", 3);

    try (var registry = front.open(sign)) {
      var leader = registry.awaitLeader();

      try (var drawing = new org.quorumkit.paxos.Simulation<>(back, 42, sign)) {
        drawing.prepare(0);
        drawing.drain();

        // Pipeline three corrections. A slot assignment alone cannot print a receipt.
        var names = List.of("Steve", "Shirley", "Steve");
        for (var name : names) {
          drawing.submit(0, name);
        }
        assertTrue(drawing.applied(0).isEmpty());
        drawing.drain();

        var previous = List.of("Dave", "Steve", "Shirley");
        for (int i = 0; i < names.size(); i++) {
          assertEquals(previous.get(i), leader.submit(names.get(i)));
          var applied = drawing.applied(0).get(i);
          assertEquals(i + 1L, applied.slot());
          assertEquals(names.get(i), applied.command());
          assertEquals(previous.get(i), applied.result());
        }

        assertEquals(3, drawing.applied(0).size());
        assertEquals(leader.readWithQuorum(), drawing.readLocal(0));
      }

      assertEquals("Steve", leader.submit("Dave"));
    }
  }
}
