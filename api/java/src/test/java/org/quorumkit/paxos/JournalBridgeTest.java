package org.quorumkit.paxos;

import static org.junit.jupiter.api.Assertions.assertEquals;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.quorumkit.internal.NativeHandle;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;

// B holds an 8 MiB till. How many of those bytes does Java copy to accept one more command? Count
// both buffers in NativeHandle.call, including status, cursor and packet lengths. The directory
// owner writes its own journal. A Java store needs the update in the reply.
@NullMarked
class JournalBridgeTest {
  // See Op in api/java/native/paxos/bridge.cpp.
  private static final int RECEIVE = 3;
  private static final int REOPEN = 5;
  private static final int REOPEN_SETS = 10;
  private static final String COMMAND = "x".repeat(64);

  @Test
  void countEveryByteOfTheRequestAndReply(@TempDir Path home) throws IOException {
    var named = new VotingSets("file", 3, List.of(3L, 5L, 6L), List.of(3L, 5L, 6L));
    for (PaxosGroup group : List.of(Paxos.majority("file", 3), named)) {
      for (var policy : List.of(group, group.withCheckpoints("name/1"))) {
        var sizes =
            policy.checkpointFormat().isPresent() ? List.of(0, Paxos.MAX_STATE_BYTES) : List.of(0);
        for (int size : sizes) {
          count(policy, Journal.memory(), size);
          count(policy, Journal.directory(Files.createTempDirectory(home, "votes")), size);
        }
      }
    }
  }

  private static void count(PaxosGroup group, Journal disk, int size) throws IOException {
    var names =
        StateMachine.returningNewState("Gale", Codec.utf8(), (before, name) -> name)
            .snapshotsWith("name/1", Codec.of(name -> new byte[size], bytes -> "Alice"));
    boolean checkpoint = group.checkpointFormat().isPresent();
    boolean named = group instanceof VotingSets;

    try (var a = group.create(0, Journal.memory(), names)) {
      try (var b = group.create(1, disk, names)) {
        a.receive(1, to(b.receive(0, to(a.prepare(), 1)), 0));
        if (checkpoint) {
          var ack = b.receive(0, to(a.submit("Alice"), 1));
          b.receive(0, to(a.receive(1, to(ack, 0)), 1));
          assertEquals(1, b.saveCheckpoint());
        }

        for (int i = 0; i < 8; i++) {
          b.receive(0, to(a.submit(COMMAND), 1));
        }
      }

      // A asks for a ninth vote, repeats it, then starts a read. The next promise reports nine
      // commands at 85 bytes each and a 25-byte marker.
      try (var b = NativeHandle.paxos()) {
        var open = b.call(named ? REOPEN_SETS : REOPEN, 1, Header.open(group, disk));
        assertEquals(0, open.get());

        int extra = named ? 43 : 0;
        int batch = 99 + extra + (checkpoint ? 6 : 0);
        int packet = 59 + extra + (checkpoint ? 10 : 0);
        // The window end, last issued slot and checkpoint size cost 20 bytes.
        int frame = 75 + (checkpoint ? 9 : 0);

        var vote = to(a.submit(COMMAND), 1);
        assertEquals(packet + 77, vote.length);
        receive(b, disk, vote, batch + 77, frame + 12 + packet + 8);
        receive(b, disk, vote, 0, frame + 12 + packet + 8);

        var marker = to(a.beginReadBarrier(), 1);
        assertEquals(packet + 17, marker.length);
        receive(b, disk, marker, batch + 17, frame + 12 + packet + 8);

        var prepare = to(a.prepare(), 1);
        assertEquals(packet, prepare.length);
        int report = packet + (checkpoint ? 28 : 0) + 4 + 9 * 85 + 25;
        receive(b, disk, prepare, batch, frame + 12 + report);
      }
    }

    try (var back = group.reopen(1, disk, names)) {
      assertEquals(4, back.status().promised());
      assertEquals(checkpoint ? 1 : 0, back.status().cut());
    }
  }

  private static void receive(NativeHandle b, Journal disk, byte[] packet, int batch, int response)
      throws IOException {
    var reply = b.call(RECEIVE, 0, packet);
    if (disk instanceof Journal.Storage storage && batch > 0) {
      // Two sequence numbers, the published length and the size of the batch.
      assertEquals(response + 24 + batch, reply.remaining());
      assertEquals(0, reply.get());
      assertEquals(1, reply.getInt());

      var next = new Journal.Cursor(reply.getLong(), reply.getLong(), reply.getInt());
      assertEquals(batch, reply.getInt());
      var data = new byte[batch];
      reply.get(data);
      storage.save(next, data);
    } else {
      assertEquals(response, reply.remaining());
      assertEquals(0, reply.get());
      assertEquals(0, reply.getInt());
    }
  }

  private static byte[] to(Step<String, String> step, int destination) {
    return step.outgoing().stream()
        .filter(packet -> packet.to() == destination)
        .findFirst()
        .orElseThrow()
        .bytes();
  }
}
