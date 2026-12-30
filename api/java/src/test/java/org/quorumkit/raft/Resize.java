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

/// Who can vote after a restart? Report each applied list and position to the launcher. The next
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
      var position =
          add
              ? leader.addVoterIfCurrent(name, approved, WAIT)
              : leader.removeVoterIfCurrent(name, approved, WAIT);

      report(position.group() + " " + position.term() + " " + position.index());

      // An approval from A, B and C cannot authorize a change after D joins.
      if (add && name.equals("d")) {
        try {
          leader.addVoterIfCurrent("e", approved, WAIT);
          throw new AssertionError("Added E with the old voter list");
        } catch (StaleMembershipException stale) {
          report("stale abc");
        }
      }
    }
  }

  private static void serve(Path marker, String edits) throws IOException, InterruptedException {
    try (var watch = marker.getFileSystem().newWatchService()) {
      // The launcher can remove a file as soon as it reads the last report.
      marker.resolveSibling(".").register(watch, ENTRY_DELETE);
      report(edits);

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
    boolean snapshot = args[0].equals("snapshot");
    boolean restore = args[0].equals("restore");
    boolean reopen = snapshot || restore || args[0].equals("reopen");
    var local = args[1];
    var tls = Transport.tls(Path.of(args[3]), Duration.ofMillis(500));
    var group = Raft.group("registry").localPeer(local).directory(Path.of(args[2])).transport(tls);
    var edits =
        StateMachine.returningNewState("", Codec.utf8(), String::concat)
            .snapshotsWith("names/1", Codec.utf8());

    if (!local.equals("a")) {
      try (var learner = group.joinAsLearner().open(edits)) {
        learner.awaitAppliedAfter(10, WAIT);
        serve(Path.of(args[4]), learner.readLocal());
      }
      return;
    }

    try (var replica = (reopen ? group : group.bootstrap("a")).open(edits)) {
      if (reopen) {
        var last = new CommitPosition(args[5], Long.parseLong(args[6]), Long.parseLong(args[7]));
        report(replica.readAtLeast(last, WAIT));
        if (restore) {
          return;
        }
      }

      var leader = replica.awaitLeadership(WAIT);
      if (reopen) {
        var removed = Raft.group("registry").localPeer("b").directory(Path.of(args[8]));
        removed.retire(membership(leader));

        if (snapshot) {
          replica.saveSnapshot();
        }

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
