import QuorumKit.ClusterHistory.Runtime.MembershipLog
import QuorumKit.Election

/-!
# Campaigns after one configuration entry

A follower can campaign before seeing a new configuration entry. A
replica that wrote the entry can campaign with the new configuration.
The two campaigns still share a voter if the entry is one legal step
from their common log prefix. This also covers a failed write that
leaves either prefix on disk.

The comparison uses one planned entry and a common prefix. It does not
establish that every pair of campaigns in a cluster meets these premises.
-/

namespace QuorumKit.ClusterHistory.MembershipLog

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

/-- Two cuts of one planned update choose the same voters or share one
side of its joint configuration. The stable lists can be disjoint. -/
theorem one_entry_cut_quorums_intersect (snapshot : Membership) (shared : List (Option Configuration))
    (before after committed firstCut secondCut : Nat) (change : MembershipChange) (next : Membership)
    (planned : planMembership (recover snapshot shared) committed (snapshot.index + shared.length + before + 1)
      change = some next) (a b : UInt64 → Bool) :
    let suffix := List.replicate before none ++ [some next.configuration] ++ List.replicate after none
    hasQuorum (recover snapshot (shared ++ suffix.take firstCut)).configuration a = true →
    hasQuorum (recover snapshot (shared ++ suffix.take secondCut)).configuration b = true →
    ∃ voter, a voter = true ∧ b voter = true := by
  dsimp only
  rw [recover_one_entry_cut, recover_one_entry_cut]
  intro first second
  obtain ⟨voters, oldSide, newSide⟩ := planMembership_shares_side _ _ _ _ _ planned
  have side (cut : Nat) :
      (if before < cut then next.configuration else (recover snapshot shared).configuration).HasSide voters := by
    split
    · exact newSide
    · exact oldSide

  obtain ⟨voter, _, votes⟩ := quorums_intersect_on _ _ voters a b
    (side firstCut) (side secondCut) first second
  exact ⟨voter, votes⟩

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
  dsimp only
  intro firstWon secondWon
  obtain ⟨voter, a, b⟩ := one_entry_cut_quorums_intersect snapshot shared before after committed firstCut secondCut
    change next planned first.votes.contains second.votes.contains firstWon secondWon
  exact same_candidate_of_recorded_grants first second voteAt voter sameTerm (firstRecorded voter a)
    (secondRecorded voter b)

end QuorumKit.ClusterHistory.MembershipLog
