package org.quorumkit.paxos;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;

@NullMarked
class ExchangeTest {
  @Test
  void onlyOneProcessCanTakeTheNextTurn(@TempDir Path directory) throws Exception {
    var group = Paxos.majority("drawing", 1);
    var votes = directory.resolve("votes");
    var disk = Store.file(votes);
    var machine = StateMachine.returningNewState("Moon", Codec.utf8(), (before, name) -> name);

    try (var peer = group.create(0, disk, machine)) {
      peer.prepare();
      peer.submit("Steve");
      assertThrows(IOException.class, () -> group.reopen(0, Store.file(votes), machine));

      // A rejected open through a second name must leave the first owner's lock intact.
      Files.createLink(directory.resolve("alias.lock"), directory.resolve("votes.lock"));
      var alias = Store.file(directory.resolve("alias"));
      assertThrows(IOException.class, () -> group.create(0, alias, machine));
      exchange(directory, "locked");
    }

    exchange(directory, "1");
    try (var peer = group.reopen(0, disk, machine)) {
      assertEquals(2, peer.status().promised());
      assertEquals(
          List.of("Steve", ""),
          peer.prepare().applied().stream().map(Step.Applied::command).toList());
      assertEquals(3, peer.submit("星").submittedSlot());
      exchange(directory, "locked");
    }

    exchange(directory, "3");
    try (var peer = group.reopen(0, disk, machine)) {
      assertEquals(4, peer.status().promised());
      var names = peer.prepare().applied().stream().map(Step.Applied::command).toList();
      assertEquals(List.of("Steve", "", "星", "Shirley"), names);
      assertEquals(5, peer.status().ballot());
    }
  }

  private static void exchange(Path directory, String turn)
      throws IOException, InterruptedException {
    var program = System.getProperty("quorumkit.paxos.exchange");
    if (program == null) {
      throw new IllegalStateException("No C++ Paxos executable");
    }

    var process =
        new ProcessBuilder(program, turn).directory(directory.toFile()).inheritIO().start();
    assertEquals(0, process.waitFor());
  }
}
