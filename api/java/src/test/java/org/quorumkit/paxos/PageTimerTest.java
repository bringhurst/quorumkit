package org.quorumkit.paxos;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.time.Duration;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.registry.RegistryNetwork;
import org.quorumkit.transport.Transport;

@NullMarked
@Timeout(15)
class PageTimerTest {
  private static final Paxos GROUP = Paxos.majority("file", 2).withCheckpoints("names/1");
  private static final int PAGES = 8;
  private static final int LENGTH = PAGES * 65536 + 1;
  private static final StateMachine<String, String, String> NAMES =
      StateMachine.returningNewState("Gale", Codec.utf8(), (before, name) -> name.repeat(LENGTH))
          .snapshotsWith("names/1", Codec.utf8());

  // A sends eight full pages and one last byte. Only a full page takes over 64 KiB on the wire.
  // Changing ballots gives each page a new identity. Lose the first copy of every new identity.
  private static final class Line implements Transport {
    private final RegistryNetwork network = new RegistryNetwork();
    private final Set<ByteBuffer> pages = ConcurrentHashMap.newKeySet();
    private final AtomicInteger repeats = new AtomicInteger();
    private final boolean loseFirstBallot;

    Line(boolean loseFirstBallot) {
      this.loseFirstBallot = loseFirstBallot;
    }

    @Override
    public Registration bind(String group, int peer, Receiver receiver) {
      return network.bind(group, peer, receiver);
    }

    @Override
    public void send(String group, int sender, int destination, byte[] packet) {
      if (packet.length > 65536) {
        if (pages.add(ByteBuffer.wrap(packet).asReadOnlyBuffer())) {
          return;
        }
        repeats.incrementAndGet();
        if (loseFirstBallot && pages.size() == 1) {
          return;
        }
      }
      network.send(group, sender, destination, packet);
    }
  }

  private static void recover(Line line) throws Exception {
    var left = Journal.memory();
    var right = Journal.memory();
    saveTill(left, right);

    try (var a = GROUP.reopenClient(0, left, NAMES, line);
        var b = GROUP.reopenClient(1, right, NAMES, line)) {
      assertEquals(GROUP, a.group());
      assertEquals("S".repeat(LENGTH), b.readWithQuorum(Duration.ofSeconds(4)));
    }
  }

  private static void saveTill(Journal left, Journal right) throws IOException {
    try (var a = GROUP.create(0, left, NAMES);
        var b = GROUP.create(1, right, NAMES)) {
      var promise = b.receive(0, a.prepare().outgoing().getFirst().bytes());
      a.receive(1, promise.outgoing().getFirst().bytes());
      var accepted = b.receive(0, a.submit("S").outgoing().getFirst().bytes());
      a.receive(1, accepted.outgoing().getFirst().bytes());
      assertEquals(1, a.saveCheckpoint());
    }
  }

  @Test
  void retryThePageWhileItsSourceStillHasTheCopy() throws Exception {
    var line = new Line(/* loseFirstBallot= */ false);
    recover(line);
    assertTrue(line.repeats.get() >= PAGES);
  }

  @Test
  void replaceTheBallotWhenThePinIsGone() throws Exception {
    var line = new Line(/* loseFirstBallot= */ true);
    recover(line);
    assertTrue(line.pages.size() > PAGES);
    assertTrue(line.repeats.get() > PAGES);
  }
}
