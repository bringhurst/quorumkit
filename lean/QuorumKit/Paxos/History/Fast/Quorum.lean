import QuorumKit.Foundation.Overlap
import QuorumKit.Paxos.Fast

/-!
# Can two names pass the same recovery test?

Give D and E to both applicants. If each still has four possible votes,
the two lists share at least three names. At least one of those three
answered the prepare. What vote did that peer report?

See *Fast Flexible Paxos*, equations 11 and 12. Quantify over both fast
quorums independently. They can be the same set.
-/

namespace QuorumKit.Paxos.History.Fast

open QuorumKit.Paxos.Fast

variable {q : Quorums} {answered : List Peer}

theorem classic_intersect (valid : q.valid = true)
    (prepared : q.classic.prepareCount ≤ q.classic.count answered) {votes : List Peer}
    (won : q.classic.acceptCount ≤ q.classic.count votes) :
    ∃ peer ∈ answered, peer ∈ votes :=
  Configuration.intersect (Bool.and_eq_true_iff.mp valid).1 prepared won

/-- The two fast quorums share enough names to meet every prepare. -/
theorem triple (valid : q.valid = true)
    (prepared : q.classic.prepareCount ≤ q.classic.count answered) {left right : Peer → Bool}
    (first : q.fastCount ≤ q.classic.peers.countP left)
    (second : q.fastCount ≤ q.classic.peers.countP right) :
    ∃ peer ∈ answered, left peer = true ∧ right peer = true := by
  have sizes := of_decide_eq_true (Bool.and_eq_true_iff.mp valid).2
  have shared := Foundation.count_overlap q.classic.peers left right
  unfold Configuration.count at prepared

  obtain ⟨peer, _, heard, both⟩ := Foundation.counts_intersect q.classic.peers
    (answered.contains ·) (fun p => left p && right p) (by omega)
  exact ⟨peer, List.contains_iff_mem.mp heard, Bool.and_eq_true_iff.mp both⟩

theorem fast_intersect (valid : q.valid = true)
    (prepared : q.classic.prepareCount ≤ q.classic.count answered) {votes : List Peer}
    (won : q.fastCount ≤ q.classic.count votes) :
    ∃ peer ∈ answered, peer ∈ votes := by
  obtain ⟨peer, heard, voted, _⟩ := triple valid prepared won won
  exact ⟨peer, heard, List.contains_iff_mem.mp voted⟩

/-- Two fast winners in the same round need a common voter even if no
coordinator ever tries to recover the drawing. -/
theorem fast_pair (valid : q.valid = true) {left right : List Peer}
    (first : q.fastCount ≤ q.classic.count left) (second : q.fastCount ≤ q.classic.count right) :
    ∃ peer ∈ left, peer ∈ right := by
  have sizes := of_decide_eq_true (Bool.and_eq_true_iff.mp valid).2
  have counts := (Bool.and_eq_true_iff.mp (Bool.and_eq_true_iff.mp valid).1).2
  simp only [validCounts, decide_eq_true_eq] at counts
  unfold Configuration.count at first second

  obtain ⟨peer, _, a, b⟩ := Foundation.counts_intersect q.classic.peers
    (left.contains ·) (right.contains ·) (by omega)
  exact ⟨peer, List.contains_iff_mem.mp a, List.contains_iff_mem.mp b⟩

variable {α : Type} [DecidableEq α] {report : Peer → Option (Vote α)} {x y : Vote α}

/-- If every voter in the overlap reported the winning vote, the test
keeps that vote even when no learner saw the decision. -/
theorem possible_of_choice {voters : List Peer} (won : q.fastCount ≤ q.classic.count voters)
    (backed : ∀ peer ∈ answered, peer ∈ voters → report peer = some x) :
    q.possible answered report x = true := by
  apply decide_eq_true
  apply Nat.le_trans won
  apply List.countP_mono_left
  intro peer _ voted
  by_cases heard : peer ∈ answered
  · simp [backed peer heard (List.contains_iff_mem.mp voted)]
  · simp [heard]

/-- One answer must support both candidates. This also covers a single
candidate: take the same list of possible voters twice. -/
theorem witness (valid : q.valid = true)
    (prepared : q.classic.prepareCount ≤ q.classic.count answered)
    (left : q.possible answered report x = true) (right : q.possible answered report y = true) :
    ∃ peer ∈ answered, report peer = some x ∧ report peer = some y := by
  unfold Quorums.possible at left right
  obtain ⟨peer, heard, a, b⟩ := triple valid prepared (of_decide_eq_true left) (of_decide_eq_true right)
  simp [heard] at a b
  exact ⟨peer, heard, a, b⟩

theorem unique (valid : q.valid = true)
    (prepared : q.classic.prepareCount ≤ q.classic.count answered)
    (left : q.possible answered report x = true) (right : q.possible answered report y = true) :
    x = y := by
  obtain ⟨_, _, a, b⟩ := witness valid prepared left right
  exact Option.some.inj (a.symm.trans b)

end QuorumKit.Paxos.History.Fast
