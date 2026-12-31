package org.quorumkit.paxos;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.time.Duration;
import java.util.List;
import java.util.Optional;
import java.util.OptionalLong;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.registry.RegistryNetwork;

/// Put two slots between automatic saves. A write and a read marker spend both of them. The
/// follower must save the same prefix even if it never starts a ballot.
@NullMarked
@Timeout(15)
class CheckpointPolicyTest {
  private static final Duration WAIT = Duration.ofSeconds(5);
  private static final StateMachine<Long, Long, Long> SUM =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum);

  private static final class Disk implements Journal.Storage {
    final Journal.Storage journal = Journal.memory();
    final CountDownLatch published = new CountDownLatch(1);

    @Override
    public Optional<Journal.Contents> load() throws IOException {
      return journal.load();
    }

    @Override
    public void save(Journal.Cursor next, byte[] data) throws IOException {
      journal.save(next, data);
      if (next.startsBase() && next.base() > 1) {
        published.countDown();
      }
    }
  }

  @Test
  void aHoleCannotAuthorizeACut() {
    var policy = new CheckpointPolicy(4);
    var waiting = new Status(Status.Phase.LEADER, 1, 1, 0, 0, 65536, 0, OptionalLong.of(65532));
    assertTrue(policy.low(waiting));
    assertFalse(policy.due(waiting));

    var last =
        new Status(
            Status.Phase.LEADER,
            1,
            1,
            Long.MAX_VALUE,
            Long.MAX_VALUE - 1,
            Long.MAX_VALUE,
            8,
            OptionalLong.of(Long.MAX_VALUE));
    assertFalse(policy.due(last));
  }

  @Test
  void saveOnBothSidesAfterARead() throws Exception {
    long pair = VotingSets.voters(0, 1);
    var sets = new VotingSets("fees", 2, List.of(pair), List.of(pair));
    var book = SUM.snapshotsWith("sum/1", Codec.int64());
    for (var policy : List.of(Paxos.majority("fees", 2), sets)) {
      var group = policy.withCheckpoints("sum/1");
      var network = new RegistryNetwork();
      var first = new Disk();
      var second = new Disk();
      try (var a = group.createClient(0, first, book, network);
          var b = group.createClient(1, second, book, network)) {
        assertThrows(IllegalArgumentException.class, () -> a.checkpointWhenRemaining(0));
        assertThrows(IllegalArgumentException.class, () -> a.checkpointWhenRemaining(65536));
        a.checkpointWhenRemaining(65534);
        b.checkpointWhenRemaining(65534);
        assertEquals(7L, a.submit(7L));
        assertEquals(0, a.progress().status().cut());
        assertEquals(7L, a.readWithQuorum());
        assertTrue(first.published.await(3, TimeUnit.SECONDS));
        assertTrue(second.published.await(3, TimeUnit.SECONDS));

        // The next write needs both owners. Their saves must have finished.
        assertEquals(9L, a.submit(2L));
        assertEquals(2, a.progress().status().cut());
        assertEquals(2, b.progress().status().cut());
      }

      // Reopen with the default manual policy. Another marker cannot trigger a save.
      try (var a = group.reopenClient(0, first, book, network);
          var b = group.reopenClient(1, second, book, network)) {
        assertEquals(2, b.progress().status().cut());
        assertEquals(9L, a.readWithQuorum());
        assertEquals(10L, a.submit(1L));
        assertEquals(2, a.progress().status().cut());
      }
    }
  }

  @Test
  void aBadEncoderCannotConsumeTheReserve() throws Exception {
    var attempts = new AtomicInteger();
    var codec =
        Codec.<Long>of(
            value -> {
              if (attempts.incrementAndGet() == 1) {
                throw new IllegalArgumentException("Cannot encode the fee book");
              }
              return Codec.int64().encode(value);
            },
            Codec.int64()::decode);
    var book = SUM.snapshotsWith("sum/1", codec);
    var fees = Paxos.majority("fees", 1).withCheckpoints("sum/1");
    try (var a = fees.createClient(0, Journal.memory(), book, new RegistryNetwork())) {
      a.checkpointWhenRemaining(65535);
      assertEquals(7L, a.submit(7L));
      assertThrows(RejectedExecutionException.class, () -> a.submit(2L));
      assertThrows(RejectedExecutionException.class, a::readWithQuorum);
      assertEquals(1, attempts.get());
      assertEquals(1, a.progress().status().issued().orElseThrow());
      assertTrue(a.progress().failure().isPresent());

      assertEquals(1, a.saveCheckpoint(WAIT).cut());
      assertTrue(a.progress().failure().isEmpty());
      assertEquals(9L, a.submit(2L));
    }
  }
}
