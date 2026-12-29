package org.quorumkit.raft;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;

/// What did the front desk miss? Compare the application callbacks and replies with the other SDKs.
@NullMarked
final class FeeReplay {
  private static final Duration WAIT = Duration.ofSeconds(10);
  private static final Duration ONE_HOP = Duration.ofMillis(1);

  // Record each application before the wait that triggered it returns.
  private final List<String> events = new ArrayList<>();

  private long collect(long total, long fee) {
    events.add("apply " + total + " " + fee);
    return total + fee;
  }

  private CommitPosition pay(Replica<Long, Long, Long> leader, long fee)
      throws InterruptedException {
    var paid = leader.submitWithPosition(fee);
    var at = paid.position();
    events.add(
        "paid " + leader.localPeer() + " " + at.term() + " " + at.index() + " " + paid.result());
    return at;
  }

  private void waitForCopies(Simulation<Long, Long, Long> book, CommitPosition at, String offline)
      throws InterruptedException {
    for (var id : List.of("0", "1", "2")) {
      if (!id.equals(offline)) {
        events.add("seen " + id + " " + book.peer(id).readAtLeast(at, WAIT));
      }
    }
  }

  private void replay() throws InterruptedException {
    var machine = StateMachine.returningNewState(0L, Codec.int64(), this::collect);
    var plan = Simulation.group("fees").voters("0", "1", "2").seed(42);
    try (var book = plan.open(machine)) {
      try {
        book.awaitLeader(ONE_HOP);
        throw new AssertionError("Election finished in one hop");
      } catch (RequestTimeoutException expected) {
        events.add("leader timeout");
      }

      var front = book.awaitLeader();
      waitForCopies(book, pay(front, 3), "");

      try {
        front.readWithQuorum(ONE_HOP);
        throw new AssertionError("Quorum read finished in one hop");
      } catch (RequestTimeoutException expected) {
        events.add("read timeout");
      }

      long packets = book.packetsInFlight();
      book.crash(front);
      if (packets == 0 || packets != book.packetsInFlight()) {
        throw new AssertionError("Expected the network to keep the packets across the crash");
      }

      events.add("crash " + front.localPeer() + " in flight " + packets);

      var next = book.awaitLeader();
      events.add("read " + next.localPeer() + " " + next.readWithQuorum());
      var bob = pay(next, 2);
      waitForCopies(book, bob, front.localPeer());

      var back = book.restart(front.localPeer());
      events.add("restart " + back.localPeer() + " " + back.readAtLeast(bob, WAIT));
    }
  }

  public static void main(String[] args) throws IOException, InterruptedException {
    var run = new FeeReplay();
    run.replay();
    Files.write(Path.of(args[0]), run.events);
  }
}
