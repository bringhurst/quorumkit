package org.quorumkit.registry;

import java.io.IOException;
import java.nio.file.Path;
import java.time.Duration;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Optional;
import java.util.Set;
import java.util.concurrent.CompletionException;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.raft.Membership;
import org.quorumkit.raft.RequestTimeoutException;
import org.quorumkit.registry.MoveJournal.Progress;
import org.quorumkit.registry.VoterMove.Stage;

/// C died just after giving D a vote. Does the next leader still see that entry? Compare a fresh
/// membership read with the operator's journal. Leave both sides of a joint change to Raft
/// (Ongaro's dissertation, §4.3). The operator checks the disk and approves any further work.
@NullMarked
public record MoveReview(
    ApprovedPlan.Key ticket,
    Approval approval,
    Optional<Progress> progress,
    Optional<Membership> current,
    Finding finding) {
  /// A matching receipt identifies an applied voter entry. A missing reply leaves the call in
  /// doubt, even when all the names match. None of these findings authorizes an edit.
  public enum Finding {
    ORIGINAL,
    PROMOTED,
    REMOVED,
    CHANGING,
    UNAVAILABLE,
    REVIEW_INVENTORY,
    REVIEW_JOURNAL,
    REVIEW_VOTERS,
    REVIEW_ADD,
    REVIEW_REMOVE
  }

  /// Stop the writer first. Reopen the plan with the operator's ticket. Use the original peer IDs
  /// on each host and find the current leader of each approved group. Share one deadline across
  /// journal reads, discovery and quorum checks.
  public static List<MoveReview> inspect(
      RaftFleet fleet, Path work, ApprovedPlan saved, Duration timeout)
      throws InterruptedException {
    long end = fleet.deadline(timeout);
    var hosts = sameZones(fleet, saved);
    var rows = new ArrayList<MoveReview>();
    for (var approval : saved.approvals()) {
      long until = fleet.share(end, saved.approvals().size() - rows.size());
      rows.add(inspectGroup(fleet, work, saved, approval, hosts, until));
    }

    return List.copyOf(rows);
  }

  // Starting D can use the last free slot. Each host should still be in its original zone.
  private static Set<String> sameZones(RaftFleet fleet, ApprovedPlan saved) {
    var zones = new HashMap<String, String>();
    for (var host : fleet.hosts()) {
      zones.put(host.name(), host.zone());
    }

    var matching = new HashSet<String>();
    for (var host : saved.plan().hosts()) {
      var zone = zones.get(host.name());
      if (zone != null && zone.equals(host.zone())) {
        matching.add(host.name());
      }
    }

    return matching;
  }

  private static MoveReview inspectGroup(
      RaftFleet fleet,
      Path work,
      ApprovedPlan saved,
      Approval approval,
      Set<String> hosts,
      long end)
      throws InterruptedException {
    var key = saved.key();
    Progress history;
    try {
      fleet.remaining(end);
      history = MoveJournal.read(work, saved, approval.group());
    } catch (RequestTimeoutException late) {
      return new MoveReview(key, approval, Optional.empty(), Optional.empty(), Finding.UNAVAILABLE);
    } catch (IOException failure) {
      if (Thread.currentThread().isInterrupted()) {
        var interrupted = new InterruptedException("Interrupted reading the journal");
        interrupted.initCause(failure);
        throw interrupted;
      }

      return new MoveReview(
          key, approval, Optional.empty(), Optional.empty(), Finding.REVIEW_JOURNAL);
    }

    var progress = Optional.of(history);
    var move = approval.move();
    var route = fleet.route(move.group());
    if (route.isEmpty()
        || !hosts.contains(move.add().name())
        || !hosts.containsAll(move.group().voters().keySet())) {
      return new MoveReview(key, approval, progress, Optional.empty(), Finding.REVIEW_INVENTORY);
    }

    Optional<Membership> current;
    try {
      current = fleet.read(route.get(), end);
    } catch (IllegalStateException | CompletionException stopped) {
      return new MoveReview(key, approval, progress, Optional.empty(), Finding.UNAVAILABLE);
    }

    var result = current.map(view -> compare(approval, history, view)).orElse(Finding.UNAVAILABLE);
    return new MoveReview(key, approval, progress, current, result);
  }

  static Finding compare(Approval approval, Progress history, Membership view) {
    var original = approval.original();
    boolean handedOff = history.entered().contains(Stage.RECHECK_FOUR);
    if (!view.group().equals(approval.group())
        || view.term() < original.term()
        || view.appliedIndex() < original.appliedIndex()
        || (handedOff && view.term() == original.term())) {
      return Finding.REVIEW_VOTERS;
    }

    if (history.last().stage() == Stage.ADD) {
      return uncertain(
          view,
          original.voters(),
          original.configurationIndex(),
          view.configurationIndex() - original.appliedIndex(),
          approval.during(),
          Finding.REVIEW_ADD);
    }

    if (history.last().stage() == Stage.REMOVE) {
      // After a handoff the new leader opens its term before starting the joint change.
      long added = history.added().orElseThrow().index();
      long entries = view.configurationIndex() - added - (handedOff ? 1 : 0);
      return uncertain(
          view, approval.during(), added, entries, approval.after(), Finding.REVIEW_REMOVE);
    }

    if (!view.stable()) {
      return Finding.REVIEW_VOTERS;
    }

    if (history.removed().isPresent()) {
      return at(view, approval.after(), history.removed().get().index(), Finding.REMOVED);
    }

    if (history.added().isPresent()) {
      return at(view, approval.during(), history.added().get().index(), Finding.PROMOTED);
    }

    return at(view, original.voters(), original.configurationIndex(), Finding.ORIGINAL);
  }

  // A correction or an election can advance the log. A change away and back or a later snapshot can
  // put the same names at another configuration index. Ask the operator to check that history.
  private static Finding at(Membership view, List<String> voters, long index, Finding match) {
    return view.configurationIndex() == index && same(view.voters(), voters)
        ? match
        : Finding.REVIEW_VOTERS;
  }

  // The log needs room for the joint entry and then the final list. A stable list on either
  // side of the call still leaves us without a receipt.
  private static Finding uncertain(
      Membership view,
      List<String> before,
      long index,
      long entries,
      List<String> after,
      Finding missing) {
    if (view.stable()) {
      if (entries >= 2 && same(view.voters(), after)) {
        return missing;
      }

      return at(view, before, index, missing);
    }

    if (view.target().isEmpty() || !same(view.target().get(), after)) {
      return Finding.REVIEW_VOTERS;
    }

    if (view.oldVoters().isEmpty()) {
      return at(view, before, index, Finding.CHANGING);
    }

    return entries >= 1 && same(view.oldVoters(), before) && same(view.voters(), after)
        ? Finding.CHANGING
        : Finding.REVIEW_VOTERS;
  }

  private static boolean same(List<String> first, List<String> second) {
    return Set.copyOf(first).equals(Set.copyOf(second));
  }
}
