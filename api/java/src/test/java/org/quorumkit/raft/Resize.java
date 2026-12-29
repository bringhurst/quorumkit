package org.quorumkit.raft;

import static java.nio.file.StandardWatchEventKinds.ENTRY_DELETE;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;

/// Who can vote after a restart? Report each applied list and receipt to the launcher. The next
/// process reopens A's log with all four of the other voters offline.
@NullMarked
final class Resize {
  private static final Duration WAIT = Duration.ofSeconds(10);

  private Resize() {}

  @SuppressWarnings("SystemOut") // The launcher reads one line per result.
  private static void report(String result) {
    IO.println(result);
  }

  private static Membership membership(Leadership<String, String, String> leader)
      throws InterruptedException {
    var view = leader.readMembership(WAIT);
    if (!view.stable()) {
      throw new AssertionError(view);
    }

    report(
        view.group()
            + " "
            + view.term()
            + " "
            + view.configurationIndex()
            + " "
            + view.appliedIndex()
            + " "
            + String.join("", view.voters()));
    return view;
  }

  private static void change(
      Leadership<String, String, String> leader, List<String> names, boolean add)
      throws InterruptedException {
    for (var name : names) {
      var approved = membership(leader);
      var receipt =
          add
              ? leader.addVoterIfCurrent(name, approved, WAIT)
              : leader.removeVoterIfCurrent(name, approved, WAIT);

      report(receipt.group() + " " + receipt.term() + " " + receipt.index());
    }
  }

  private static void serve(Path marker, String sales) throws IOException, InterruptedException {
    try (var watch = marker.getFileSystem().newWatchService()) {
      // The launcher can remove a file as soon as it reads the last report.
      marker.resolveSibling(".").register(watch, ENTRY_DELETE);
      report(sales);

      while (Files.exists(marker)) {
        var key = watch.take();
        key.pollEvents();
        if (!key.reset()) {
          throw new IOException("Lost the run directory");
        }
      }
    }
  }

  public static void main(String[] args) throws IOException, InterruptedException {
    boolean reopen = args[0].equals("reopen");
    var local = args[1];
    var tls = Transport.tls(Path.of(args[3]), Duration.ofMillis(500));
    var group = Raft.group("registry").localPeer(local).directory(Path.of(args[2])).transport(tls);
    var sales = StateMachine.returningNewState("", Codec.utf8(), String::concat);

    if (!local.equals("a")) {
      try (var learner = group.joinAsLearner().open(sales)) {
        learner.awaitAppliedAfter(10, WAIT);
        serve(Path.of(args[4]), learner.readLocal());
      }
      return;
    }

    try (var replica = (reopen ? group : group.bootstrap("a")).open(sales)) {
      var leader = replica.awaitLeadership(WAIT);
      if (reopen) {
        membership(leader);
        report(leader.submit("Gus", WAIT));
        return;
      }

      leader.submit("Steve", WAIT);
      change(leader, List.of("b", "c", "d", "e"), /* add= */ true);
      serve(Path.of(args[0]), leader.submit("Shirley", WAIT));

      change(leader, List.of("e", "d", "c", "b"), /* add= */ false);
      membership(leader);
    }
  }
}
