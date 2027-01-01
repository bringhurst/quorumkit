package org.quorumkit.raft;

import static java.nio.file.StandardWatchEventKinds.ENTRY_DELETE;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.Arrays;
import java.util.List;
import java.util.Optional;
import java.util.OptionalLong;
import java.util.concurrent.atomic.AtomicInteger;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;

/// Who can vote after a restart? Report each applied list and position to the launcher. The next
/// process reopens A's log with all four of the other voters offline.
@NullMarked
final class Resize {
  private static final Duration WAIT = Duration.ofSeconds(10);
  private static final int IMAGE_SIZE = 64 * 1024 * 1024;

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

  // Every host sends Steve followed by zero bytes to the last legal byte.
  private static Codec<String> padded(AtomicInteger restores) {
    return Codec.of(
        name -> {
          if (!name.equals("Steve")) {
            throw new AssertionError(name);
          }
          return Arrays.copyOf(Codec.utf8().encode(name), IMAGE_SIZE);
        },
        bytes -> {
          if (bytes.length != IMAGE_SIZE || restores.incrementAndGet() != 1) {
            throw new AssertionError("Unexpected image");
          }
          for (int index = 5; index < IMAGE_SIZE; ++index) {
            if (bytes[index] != 0) {
              throw new AssertionError("Unexpected byte at " + index);
            }
          }
          return Codec.utf8().decode(Arrays.copyOf(bytes, 5));
        });
  }

  private static SnapshotPool.Request request(long index, long free) {
    var policy =
        new SnapshotPolicy(OptionalLong.of(index), OptionalLong.empty(), Optional.empty(), 1);
    return new SnapshotPool.Request(
        policy,
        SnapshotPolicy.Check.ROUTINE,
        IMAGE_SIZE,
        128 << 20,
        8 << 20,
        4096,
        index,
        OptionalLong.of(free),
        Optional.empty());
  }

  // The same two volume readings reach every host. Only the second
  // one can pay for the whole stage and leave the reserve intact.
  private static void capture(Replica<?, ?, ?> owner, long term, long index)
      throws InterruptedException {
    owner.paceSnapshotTransfers(new SnapshotPool.Rate(8 << 20, 68 << 20));
    try (var packets = new TransferPool(1, 476L << 20, 6, Duration.ofMillis(500))) {
      owner.shareSnapshotTransfers(packets);
    }

    var timeout = Duration.ofSeconds(9);
    try (var pool = new SnapshotPool(1, 512 << 20, 68 << 20, 16 << 20, Optional.empty())) {
      var low = owner.saveSnapshot(pool, request(index, 16 << 20), timeout);
      if (!(low instanceof SnapshotPool.Skipped skip)
          || skip.reason() != SnapshotPool.Reason.RESERVE) {
        throw new AssertionError(low);
      }
      var ready = request(index, 128 << 20);
      var cut = new CommitPosition(owner.group(), term, index);
      var saved = owner.saveSnapshot(pool, ready, timeout);
      if (!saved.equals(new SnapshotPool.Saved(cut, SnapshotPlan.Action.ENTRIES))) {
        throw new AssertionError(saved);
      }

      var covered = owner.saveSnapshot(pool, ready, timeout);
      if (!covered.equals(
          new SnapshotPool.Skipped(
              SnapshotPool.Reason.UNCHANGED, Optional.of(cut), Optional.empty()))) {
        throw new AssertionError(covered);
      }
    }
  }

  private static void checkUsage(Replica<?, ?, ?> owner, long cut, long gus, long bytes)
      throws InterruptedException {
    var policy =
        new SnapshotPolicy(OptionalLong.empty(), OptionalLong.of(bytes), Optional.empty(), 1);
    var plan = owner.planSnapshot(policy, SnapshotPolicy.Check.ROUTINE);
    var usage = plan.usage();
    // A new election can append a no-op after Gus. Count its header too.
    if (plan.action() != SnapshotPlan.Action.BYTES
        || !plan.due()
        || usage.applied() < gus
        || usage.latestChange().orElseThrow() != gus
        || usage.sinceSnapshot().entries() != usage.applied() - cut
        || usage.sinceSnapshot().bytes().orElseThrow() != bytes + 24 * (usage.applied() - gus)) {
      throw new AssertionError(plan);
    }
  }

  private static void checkImage(
      Replica<?, ?, ?> owner, long term, boolean transfer, boolean restored)
      throws InterruptedException {
    var view = owner.diagnostics();
    long cut = transfer ? 2 : 20;
    long gus = transfer ? 6 : 21;
    var log = view.log();
    var snapshot = new Diagnostics.Position(term, cut);
    var activation =
        restored ? Optional.of(new CommitPosition("registry", term, cut)) : Optional.empty();

    if (view.stopped()
        || view.needsDrain()
        || view.image().isPresent()
        || !log.snapshot().orElseThrow().equals(snapshot)
        || log.firstIndex() != cut + 1
        || log.tip().orElseThrow().index() < log.committed()
        || log.committed() < log.applied()
        || log.applied() < gus
        || !view.lastRestore().equals(activation)
        || !view.lastUpdate().orElseThrow().equals(new CommitPosition("registry", term, gus))) {
      throw new AssertionError(view);
    }

    checkUsage(owner, cut, gus, transfer ? 121 : 27);
    var seen = owner.installations();
    if (seen.reopened() + seen.activated() != (restored ? 1 : 0)
        || seen.validated() != seen.published()
        || seen.published() != seen.ready()
        || seen.ready() != seen.activated()) {
      throw new AssertionError(seen);
    }
    if (seen.activated() != 0
        && (!seen.edit().cut().orElseThrow().equals(snapshot)
            || seen.edit().firstIndex().orElseThrow() != 1
            || seen.edit().publication() != Installations.Publication.PUBLISHED
            || seen.edit().through() != Installations.Step.LOAD_RETURNED
            || seen.offers() != 1 + seen.covered()
            || seen.imageBytes() != seen.offers() * (IMAGE_SIZE + 66L))) {
      throw new AssertionError(seen);
    }

    var sent = owner.snapshotTransfers();
    if (sent.saturated()
        || sent.outstanding() != 0
        || sent.replies() + sent.noReply() != sent.encoded()) {
      throw new AssertionError(sent);
    }
    if (transfer && !restored) {
      long packet = IMAGE_SIZE + 97L;
      if (!sent.latest().orElseThrow().equals(snapshot)
          || sent.encoded() != sent.retries() + 1
          || sent.replies() == 0
          || sent.peakRequestBytes() != packet
          || sent.requestBytes() != sent.encoded() * packet
          || sent.retryBytes() != sent.retries() * packet) {
        throw new AssertionError(sent);
      }
    } else if (sent.encoded() != 0 || sent.latest().isPresent()) {
      throw new AssertionError(sent);
    }

    var batch = owner.takeSnapshotSaves();
    if (batch.dropped() != 0
        || batch.records().size() != (restored ? 0 : 1)
        || !owner.latestSnapshotSave().equals(batch.records().stream().findFirst())) {
      throw new AssertionError(batch);
    }
    if (!restored) {
      var save = batch.records().getFirst();
      if (save.result() != SnapshotSave.Result.COMPLETE
          || save.trigger() != SnapshotPlan.Action.ENTRIES
          || !save.cut().orElseThrow().equals(snapshot)
          || save.stateBytes() != (transfer ? IMAGE_SIZE : 12)
          || save.imageBytes() != (transfer ? IMAGE_SIZE + 66 : 77)) {
        throw new AssertionError(save);
      }
    }
  }

  public static void main(String[] args) throws IOException, InterruptedException {
    boolean replay = args[0].equals("replay");
    boolean transfer = replay || args[0].equals("transfer");
    boolean snapshot = args[0].equals("snapshot");
    boolean restore = replay || args[0].equals("restore");
    boolean reopen = snapshot || restore || args[0].equals("reopen");
    var local = args[1];
    var tls = Transport.tls(Path.of(args[3]), Duration.ofMillis(transfer ? 9000 : 500));
    var group = Raft.group("registry").localPeer(local).directory(Path.of(args[2])).transport(tls);
    var restores = new AtomicInteger();
    var machine = StateMachine.returningNewState("", Codec.utf8(), String::concat);
    var edits =
        transfer
            ? machine.snapshotsWith("padded/1", padded(restores))
            : machine.snapshotsWith("names/1", Codec.utf8());

    if (!local.equals("a") && !reopen) {
      try (var stages = new TransferPool(1, 476L << 20, 6, Duration.ofMillis(500));
          var learner = group.snapshotInstalls(stages).joinAsLearner().open(edits)) {
        learner.awaitAppliedAfter(transfer ? 5 : 10, WAIT);
        if (transfer) {
          if (restores.get() != 1 || learner.installations().activated() != 1) {
            throw new AssertionError("Missing restore");
          }
          checkImage(learner, 2, /* transfer= */ true, /* restored= */ true);
        }

        long peak = transfer ? IMAGE_SIZE + 66L + 6 * (IMAGE_SIZE + 97L) : 0;
        var expected = new TransferPool.Usage(0, 0, transfer ? 1 : 0, peak, 0);
        if (!stages.usage().orElseThrow().equals(expected)) {
          throw new AssertionError("Unexpected receiver charge after installation");
        }
        serve(Path.of(args[4]), learner.readLocal());
      }
      return;
    }

    try (var replica = (reopen ? group : group.bootstrap("a")).open(edits)) {
      if (reopen) {
        var last = new CommitPosition(args[5], Long.parseLong(args[6]), Long.parseLong(args[7]));
        var state = replica.readAtLeast(last, WAIT);
        if (restore) {
          if (replica.installations().reopened() != 1) {
            throw new AssertionError("Missing disk activation");
          }
          checkImage(replica, last.term(), transfer, /* restored= */ true);
        }
        if (replay) {
          if (restores.get() != 1) {
            throw new AssertionError("Missing restore on reopen");
          }
          serve(Path.of(args[4]), state);
          return;
        }
        report(state);
        if (restore) {
          return;
        }
      }

      var leader = replica.awaitLeadership(WAIT);
      if (transfer) {
        leader.submit("Steve", WAIT);
        capture(replica, leader.term(), 2);
        leader.submit("Shirley", WAIT);
        change(leader, List.of("b"), /* add= */ true);
        membership(leader);
        var state = leader.submit("Gus", WAIT);
        checkImage(replica, leader.term(), /* transfer= */ true, /* restored= */ false);
        serve(Path.of(args[4]), state);
        return;
      }

      if (reopen) {
        var removed = Raft.group("registry").localPeer("b").directory(Path.of(args[8]));
        removed.retire(membership(leader));

        if (snapshot) {
          capture(replica, leader.term(), 20);
        }

        var state = leader.submit("Gus", WAIT);
        if (snapshot) {
          checkImage(replica, leader.term(), /* transfer= */ false, /* restored= */ false);
        }
        report(state);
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
