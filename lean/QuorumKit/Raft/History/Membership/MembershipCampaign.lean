import QuorumKit.Raft.History.Membership.MembershipLog
import QuorumKit.Raft.Election

/-!
# Campaigns after a configuration entry

A follower can campaign before seeing a new configuration entry. A
replica that wrote the entry can campaign with the new configuration.
The two campaigns still share a voter if the entry is one legal step
from their common log prefix. This also covers a failed write that
leaves either prefix on disk.

Each suffix has at most one planned entry. Candidates can have different
plans from an earlier leader. Both plans need the same side of the common
configuration. This comparison does not establish that every pair of
campaigns in a cluster can reach a common prefix of this form.
-/

namespace QuorumKit.Raft.History.MembershipLog

private theorem latest_data (base count : Nat) :
    latest base (List.replicate count (none : Option Configuration)) = none := by
  induction count generalizing base with
  | zero => rfl
  | succ count ih => simp [List.replicate_succ, latest, ih]

/-- A missing configuration leaves the prefix's voters in use. A
surviving entry activates its voters even if it has yet to commit. -/
theorem recover_one_entry_cut (snapshot : Membership) (shared : List (Option Configuration))
    (before after keep : Nat) (configuration : Configuration) :
    let suffix := List.replicate before none ++ [some configuration] ++ List.replicate after none
    (recover snapshot (shared ++ suffix.take keep)).configuration =
      if before < keep then configuration else (recover snapshot shared).configuration := by
  dsimp only
  rw [recover_append snapshot shared, List.take_append, List.take_append]
  rw [latest_append, latest_append]
  simp only [List.length_append, List.length_replicate, List.length_singleton, List.take_replicate, latest_data,
    Option.none_or]
  by_cases present : before < keep
  · have positive : keep - before = (keep - before - 1) + 1 := by omega
    rw [positive]
    simp [List.take_succ_cons, latest, present]
  · have zero : keep - before = 0 := by omega
    simp [zero, latest, present]

/-- A cut through one planned configuration entry keeps the side that
would have been needed before the entry. -/
theorem cut_keeps_transition_side (snapshot : Membership) (shared : List (Option Configuration))
    (before after committed keep : Nat) (change : MembershipChange) (next : Membership)
    (planned : planMembership (recover snapshot shared) committed (snapshot.index + shared.length + before + 1)
      change = some next) :
    let suffix := List.replicate before none ++ [some next.configuration] ++ List.replicate after none
    (recover snapshot (shared ++ suffix.take keep)).configuration.HasSide
      (recover snapshot shared).configuration.transitionSide := by
  dsimp only
  rw [recover_one_entry_cut]
  split
  · exact planMembership_keeps_transition_side _ _ _ _ _ planned
  · exact Configuration.has_transition_side _

/-- A suffix with one configuration entry proposed after the shared
prefix. The commit index and the preceding data determine its position. -/
structure PlannedSuffix (snapshot : Membership) (shared : List (Option Configuration)) where
  before : Nat
  after : Nat
  committed : Nat
  change : MembershipChange
  next : Membership
  planned : planMembership (recover snapshot shared) committed
    (snapshot.index + shared.length + before + 1) change = some next

def PlannedSuffix.recovered {snapshot shared} (suffix : PlannedSuffix snapshot shared) (keep : Nat) : Configuration :=
  let tail := List.replicate suffix.before none ++ [some suffix.next.configuration] ++ List.replicate suffix.after none
  (recover snapshot (shared ++ tail.take keep)).configuration

theorem PlannedSuffix.recovered_has_side {snapshot shared} (suffix : PlannedSuffix snapshot shared) (keep : Nat) :
    (suffix.recovered keep).HasSide (recover snapshot shared).configuration.transitionSide :=
  cut_keeps_transition_side snapshot shared suffix.before suffix.after suffix.committed keep
    suffix.change suffix.next suffix.planned

/-- Competing cuts may contain different configuration entries and have
different lengths. Each comes from one legal plan from the same prefix.
Two quorums still need a voter from the common side. -/
theorem competing_plan_quorums_intersect {snapshot shared} (a b : PlannedSuffix snapshot shared)
    (firstCut secondCut : Nat) (firstVotes secondVotes : UInt64 → Bool)
    (first : hasQuorum (a.recovered firstCut) firstVotes = true)
    (second : hasQuorum (b.recovered secondCut) secondVotes = true) :
    ∃ voter, firstVotes voter = true ∧ secondVotes voter = true := by
  obtain ⟨voter, _, votes⟩ := quorums_intersect_on _ _ _ firstVotes secondVotes
    (a.recovered_has_side firstCut) (b.recovered_has_side secondCut) first second
  exact ⟨voter, votes⟩

/-- Two cuts of one planned update choose the same voters or share one
side of its joint configuration. The stable lists can be disjoint. -/
theorem one_entry_cut_quorums_intersect (snapshot : Membership) (shared : List (Option Configuration))
    (before after committed firstCut secondCut : Nat) (change : MembershipChange) (next : Membership)
    (planned : planMembership (recover snapshot shared) committed (snapshot.index + shared.length + before + 1)
      change = some next) (a b : UInt64 → Bool) :

    -- Mark the one configuration entry in the suffix. Ordinary commands on either side
    -- leave the voter list alone.
    let suffix := List.replicate before none ++ [some next.configuration] ++ List.replicate after none
    hasQuorum (recover snapshot (shared ++ suffix.take firstCut)).configuration a = true →
    hasQuorum (recover snapshot (shared ++ suffix.take secondCut)).configuration b = true →
    ∃ voter, a voter = true ∧ b voter = true := by
  let update : PlannedSuffix snapshot shared := ⟨before, after, committed, change, next, planned⟩
  exact competing_plan_quorums_intersect update update firstCut secondCut a b

/-- Different planned changes do not let both campaigns win with
different candidates in one term. The shared voter has one durable vote. -/
theorem competing_plan_same_candidate {snapshot shared} (a b : PlannedSuffix snapshot shared) (firstCut secondCut : Nat)
    (first second : Campaign) (voteAt : UInt64 → UInt64 → Option UInt64) (sameTerm : first.term = second.term)
    (firstRecorded : ∀ voter, first.votes.contains voter → voteAt voter first.term = some first.candidate)
    (secondRecorded : ∀ voter, second.votes.contains voter → voteAt voter second.term = some second.candidate)
    (firstWon : elected (a.recovered firstCut) first = true) (secondWon : elected (b.recovered secondCut) second = true) :
    first.candidate = second.candidate := by
  obtain ⟨voter, firstVote, secondVote⟩ := competing_plan_quorums_intersect a b firstCut secondCut
    first.votes.contains second.votes.contains firstWon secondWon
  exact same_candidate_of_recorded_grants first second voteAt voter sameTerm
    (firstRecorded voter firstVote) (secondRecorded voter secondVote)

/-- Replaying votes or reopening a replica after this write cannot
elect two leaders in one term. Counted votes must name the candidate
in the durable vote record for that term. -/
theorem one_entry_cut_same_candidate (snapshot : Membership) (shared : List (Option Configuration))
    (before after committed firstCut secondCut : Nat) (change : MembershipChange) (next : Membership)
    (planned : planMembership (recover snapshot shared) committed (snapshot.index + shared.length + before + 1)
      change = some next) (first second : Campaign) (voteAt : UInt64 → UInt64 → Option UInt64)
    (sameTerm : first.term = second.term)
    (firstRecorded : ∀ voter, first.votes.contains voter → voteAt voter first.term = some first.candidate)
    (secondRecorded : ∀ voter, second.votes.contains voter → voteAt voter second.term = some second.candidate) :
    let suffix := List.replicate before none ++ [some next.configuration] ++ List.replicate after none
    elected (recover snapshot (shared ++ suffix.take firstCut)).configuration first = true →
    elected (recover snapshot (shared ++ suffix.take secondCut)).configuration second = true →
    first.candidate = second.candidate := by
  let update : PlannedSuffix snapshot shared := ⟨before, after, committed, change, next, planned⟩
  exact competing_plan_same_candidate update update firstCut secondCut first second voteAt sameTerm
    firstRecorded secondRecorded

end QuorumKit.Raft.History.MembershipLog
