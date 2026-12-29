package org.quorumkit.registry;

import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Optional;
import java.util.Set;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.raft.Membership;
import org.quorumkit.raft.Voters;
import org.quorumkit.registry.Placement.Move;
import org.quorumkit.registry.RaftFleet.Plan;
import org.quorumkit.registry.RaftFleet.Step;

/// Which voters did Alice approve? Keep her plan, the new peer ID and the number of extra failures
/// she wants the group to survive. Both changes pass through the list with four voters.
@NullMarked
public record Approval(Plan plan, Step step, String learner, int losses) {
  public Approval {
    if (!(step.advice() instanceof Move move)
        || !plan.forGroup(move.group().name()).equals(step)
        || !plan.host().equals(move.remove())
        || !move.group().voters().containsKey(move.remove())
        || move.group().voters().containsKey(move.add().name())
        || move.group().voters().containsValue(learner)
        || learner.isBlank()
        || losses < 0) {
      throw new IllegalArgumentException("Choose a move, a new peer ID and a failure count");
    }
  }

  public Move move() {
    return (Move) step.advice();
  }

  public String group() {
    return move().group().name();
  }

  public Membership original() {
    return step.membership().orElseThrow();
  }

  public String retiring() {
    return Optional.ofNullable(move().group().voters().get(plan.host())).orElseThrow();
  }

  public List<String> during() {
    var four = new ArrayList<>(original().voters());
    four.add(learner);
    return List.copyOf(four);
  }

  public List<String> after() {
    var old = retiring();
    return during().stream().filter(peer -> !peer.equals(old)).toList();
  }

  /// Translate the hosts into this group's peer IDs. Assume the learner catches up on its host.
  /// Both lists need a majority at each change. See the Raft paper, section 6.
  public boolean canProceed(Set<String> available) {
    if (!available.contains(move().add().name())) {
      return false;
    }

    var up = new HashSet<String>();
    for (var voter : move().group().voters().entrySet()) {
      if (available.contains(voter.getKey())) {
        up.add(voter.getValue());
      }
    }

    up.add(learner);

    var four = during();
    return Voters.joint(original().voters(), four).canLose(up, losses)
        && Voters.joint(four, after()).canLose(up, losses);
  }
}
