import QuorumKit.Paxos.History.Fast.Selection

/-!
# Can a later round change the winning caption?

ACDE chose Steve in round one. The next coordinator finds one vote from
round three. Could that vote say Shirley? Look at the promises that
allowed it. Keep going back until the highest vote is in round one.

Lamport, *Fast Paxos*, §3.1, separates these two cases. At the winning
round the voters can disagree. Above it, every vote must agree.
-/

namespace QuorumKit.Paxos.History.Fast

open QuorumKit.Paxos.Fast

/-- One drawing uses slot one. Acceptors use the ordinary promise and
single-vote rules. A classic coordinator picks one name for its round.
Fast voters can act on different proposals within their permissions. -/
structure Drawing (α : Type) [DecidableEq α] where
  rules : Quorums
  valid : rules.valid = true
  logs : Peer → Local α
  recorded : ∀ peer, Recorded (logs peer)
  classic : ∀ a b x y, (1, x) ∈ (logs a).votes → (1, y) ∈ (logs b).votes →
    x.ballot = y.ballot → kind x.ballot = .classic → x = y
  authority : ∀ peer v, (1, v) ∈ (logs peer).votes → ∃ replies permission,
    (∀ r ∈ replies, Reported logs 1 v.ballot r) ∧
    rules.recover v.ballot replies = some permission ∧ permission.allows v.value = true

namespace Drawing

variable {α : Type} [DecidableEq α] (run : Drawing α) {win next : Vote α}
  {round : Ballot} {replies : List (Promise α)}

def Chosen (win : Vote α) : Prop :=
  ∃ voters, run.rules.needed win.ballot ≤ run.rules.classic.count voters ∧
    ∀ peer ∈ voters, (1, win) ∈ (run.logs peer).votes

theorem learned_chosen {votes : List (Peer × Vote α)}
    (authentic : ∀ r ∈ votes, (1, r.2) ∈ (run.logs r.1).votes)
    (observed : run.rules.learned win votes = true) : run.Chosen win :=
  ⟨supporters win votes, of_decide_eq_true (Bool.and_eq_true_iff.mp observed).2,
    supporter_saved authentic⟩

theorem voter (won : run.Chosen win) : ∃ peer, (1, win) ∈ (run.logs peer).votes := by
  obtain ⟨peers, enough, saved⟩ := won
  cases peers with
  | nil =>
    have valid := run.valid
    simp [Quorums.valid, Configuration.valid, validCounts] at valid
    simp [Configuration.count, Quorums.needed] at enough
    split at enough <;> omega
  | cons peer _ => exact ⟨peer, saved peer List.mem_cons_self⟩

/-- A prepare reply carrying a vote identifies its voter and a smaller
round. The induction below only needs one such disk for each vote. -/
private theorem earlier (genuine : ∀ r ∈ replies, Reported run.logs 1 round r)
    {v : Vote α} (present : v ∈ replies.filterMap Promise.accepted) :
    ∃ peer, (1, v) ∈ (run.logs peer).votes ∧ v.ballot < round := by
  obtain ⟨r, member, vote⟩ := List.mem_filterMap.mp present
  obtain ⟨image, saved, atSlot⟩ := genuine r member
  exact ⟨r.peer, ((run.recorded r.peer).report saved).origin 1 v (atSlot.trans vote)⟩

/-- Every responding member of the winning quorum reports that vote
or one saved in a higher round. This holds even for a delayed reply. -/
private theorem covers (genuine : ∀ r ∈ replies, Reported run.logs 1 round r)
    (later : win.ballot < round) {peer : Peer} (heard : peer ∈ replies.map Promise.peer)
    (saved : (1, win) ∈ (run.logs peer).votes) :
    ∃ v ∈ replies.filterMap Promise.accepted, report replies peer = some v ∧
      win.ballot ≤ v.ballot ∧ (1, v) ∈ (run.logs peer).votes := by
  obtain ⟨r, member, rfl, read⟩ := lookup heard
  obtain ⟨image, sent, atSlot⟩ := genuine r member
  have history := (run.recorded r.peer).report sent
  obtain ⟨v, found, lower⟩ := history.covers 1 win saved later
  have vote := atSlot.symm.trans found
  exact ⟨v, List.mem_filterMap.mpr ⟨r, member, vote⟩, read.trans vote, lower,
    (history.origin 1 v found).1⟩

private theorem prepared_of_recover {rule : Permission α}
    (recovered : run.rules.recover round replies = some rule) :
    run.rules.prepared round replies = true := by
  unfold Quorums.recover at recovered
  split at recovered
  · assumption
  · contradiction

/-- A winning vote forces every later prepare to name the same value.
In particular a coordinator with `free` permission has no earlier winner. -/
theorem forces {round : Ballot} {replies : List (Promise α)} (won : run.Chosen win)
    (later : win.ballot < round)
    (genuine : ∀ r ∈ replies, Reported run.logs 1 round r)
    (prepared : run.rules.prepared round replies = true) :
    run.rules.recover round replies = some (.only win.value) := by
  have enough := of_decide_eq_true (Bool.and_eq_true_iff.mp prepared).2
  obtain ⟨voters, count, saved⟩ := won
  have meets : ∃ peer ∈ replies.map Promise.peer, peer ∈ voters := by
    unfold Quorums.needed at count
    split at count
    · exact classic_intersect run.valid enough count
    · exact fast_intersect run.valid enough count

  obtain ⟨peer, heard, member⟩ := meets
  obtain ⟨prior, present, _, lower, _⟩ := run.covers genuine later heard (saved peer member)
  simp only [Quorums.recover, prepared, ↓reduceIte]
  cases selection : highest (replies.filterMap Promise.accepted) with
  | none =>
    rw [highest_empty selection] at present
    contradiction
  | some best =>
    obtain ⟨top, maximum⟩ := highest_spec selection
    have floor := UInt64.le_trans lower (maximum prior present)
    by_cases collision : win.ballot = best.ballot ∧ kind best.ballot = .fast
    · -- Every voter in the overlap still reports the winning vote.
      obtain ⟨same, fast⟩ := collision
      apply pick_possible run.valid enough fast same
      simp [Quorums.needed, same, fast] at count
      apply possible_of_choice count
      intro p answered voted
      obtain ⟨v, seen, reply, bound, disk⟩ := run.covers genuine later answered (saved p voted)
      have equal := UInt64.le_antisymm bound (same.symm ▸ maximum v seen)
      exact reply.trans (congrArg some ((run.recorded p).one_vote disk (saved p voted) equal.symm))

    -- A classic winner fixes its round. In every higher round the
    -- promises that authorized each reported vote already fixed its name.
    have fixed : ∀ v ∈ replies.filterMap Promise.accepted, v.ballot = best.ballot → v = ⟨best.ballot, win.value⟩ := by
      intro v seen same
      obtain ⟨p, vote, below⟩ := run.earlier genuine seen
      by_cases equal : win.ballot = best.ballot
      · have classic : kind best.ballot = .classic := by
          cases h : kind best.ballot with
          | fast => exact False.elim (collision ⟨equal, h⟩)
          | classic => rfl
        have old := run.classic peer p win v (saved peer member) vote (equal.trans same.symm)
          (equal.symm ▸ classic)
        rw [← old, ← equal]
      · obtain ⟨priorReplies, rule, authentic, recovered, allowed⟩ := run.authority p v vote
        have ready := run.prepared_of_recover recovered
        have above : win.ballot < v.ballot := same.symm ▸ UInt64.lt_of_le_of_ne floor equal
        have must := forces ⟨voters, count, saved⟩ above authentic ready
        rw [must] at recovered
        cases recovered
        have value : v.value = win.value := of_decide_eq_true allowed
        rw [← same, ← value]

    have bestVote := fixed best top rfl
    have unanimous := pick_unanimous run.rules (best := best) (replies := replies)
      (fun v seen same => (fixed v seen same).trans bestVote.symm)
    exact unanimous.trans (by rw [bestVote])
termination_by round.toNat
decreasing_by exact UInt64.lt_iff_toNat_lt.mp below

/-- The fresh branch rules out every lower choice, including a decision
whose acknowledgments all went missing. -/
theorem free (genuine : ∀ r ∈ replies, Reported run.logs 1 round r)
    (openRound : run.rules.recover round replies = some .free)
    (later : win.ballot < round) : ¬ run.Chosen win := by
  intro won
  have fixed := run.forces won later genuine (run.prepared_of_recover openRound)
  rw [fixed] at openRound
  cases openRound

private theorem preserves (first : run.Chosen win) (second : run.Chosen next)
    (later : win.ballot < next.ballot) : win.value = next.value := by
  obtain ⟨peer, vote⟩ := run.voter second
  obtain ⟨_, _, genuine, recovered, allowed⟩ := run.authority peer next vote
  rw [run.forces first later genuine (run.prepared_of_recover recovered)] at recovered
  cases recovered
  exact (of_decide_eq_true allowed).symm

/-- In one fast round the two sets of voters meet. Across rounds the
later coordinator has to protect the first decision. -/
theorem agreement (first : run.Chosen win) (second : run.Chosen next) :
    win.value = next.value := by
  by_cases equal : win.ballot = next.ballot
  · cases round : kind win.ballot with
    | classic =>
      obtain ⟨a, left⟩ := run.voter first
      obtain ⟨b, right⟩ := run.voter second
      exact congrArg Vote.value (run.classic a b win next left right equal round)
    | fast =>
      obtain ⟨xs, left, one⟩ := first
      obtain ⟨ys, right, two⟩ := second
      simp [Quorums.needed, ← equal, round] at left right
      obtain ⟨peer, x, y⟩ := fast_pair run.valid left right
      exact congrArg Vote.value ((run.recorded peer).one_vote (one peer x) (two peer y) equal)

  rcases UInt64.le_total win.ballot next.ballot with order | order
  · exact run.preserves first second (UInt64.lt_of_le_of_ne order equal)
  · exact (run.preserves second first (UInt64.lt_of_le_of_ne order (Ne.symm equal))).symm

end Drawing
end QuorumKit.Paxos.History.Fast
