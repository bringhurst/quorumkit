package org.quorumkit.paxos.ring;

import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.paxos.Step;

/// Which votes did B forward? A step that advances a vote lists the prefix through B. A decision
/// relay carries the whole voting prefix. A local promise can already name a newer path.
///
/// @param <C> command type
/// @param <R> receipt type
/// @param ballot ballot of the vote or decision, zero for other events
/// @param path voting and relay path for that ballot
/// @param passed voters in order through the last vote in this step
/// @param outgoing packets ready to send under this peer's identity
/// @param applied newly applied command and receipt, empty before learning or on a duplicate
@NullMarked
public record Hop<C, R>(
    long ballot,
    List<Integer> path,
    List<Integer> passed,
    List<Step.Packet> outgoing,
    List<Step.Applied<C, R>> applied) {
  /// Copy the progress and results for the caller.
  ///
  /// @param ballot ballot of this hop
  /// @param path voting and relay path
  /// @param passed voting prefix
  /// @param outgoing packets to send
  /// @param applied commands and receipts
  public Hop(
      long ballot,
      List<Integer> path,
      List<Integer> passed,
      List<Step.Packet> outgoing,
      List<Step.Applied<C, R>> applied) {
    this.ballot = ballot;
    this.path = List.copyOf(path);
    this.passed = List.copyOf(passed);
    this.outgoing = List.copyOf(outgoing);
    this.applied = List.copyOf(applied);
  }
}
