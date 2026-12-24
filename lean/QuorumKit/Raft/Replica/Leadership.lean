import QuorumKit.Raft.Replica.Membership
import QuorumKit.Raft.Commit

/-!
# What did B acknowledge?

A has heard from B. Did B write entry 7? A contact can help A decide
whether to step down. To advance commit, A needs durable matches through
an entry in its own term. Try counting an entry from the previous term
in Figure 8 of the [Raft paper](https://raft.github.io/raft.pdf), §5.4.2.

For the contact check see [Ongaro's thesis](https://web.stanford.edu/~ouster/cgi-bin/papers/OngaroPhD.pdf),
§6.2. The host decides when to run it and which replies are recent.
-/

namespace QuorumKit.Raft

/-- The host passes only durable matches. Use the campaign configuration
until the leader appends a membership record. -/
def commitAsLeader (state : ReplicaState) (matchIndex : UInt64 → Nat) (committed : Nat)
    (entries : List (Nat × UInt64)) : Nat :=
  match activeMembership state with
  | some membership => leaderCommit membership.configuration matchIndex state.hard.term committed entries
  | none => committed

/-- Query the active leader's quorum without changing the replica. The host
chooses which contacts count, including whether to count the leader. -/
def hasLeaderQuorum (state : ReplicaState) (contacts : List UInt64) : Bool :=
  (activeMembership state).any fun membership => hasQuorum membership.configuration contacts.contains

/-- Step down when replies in the leader's contact window do not form a
quorum. See Ongaro's thesis, §6.2. The check grants no lease and does not
change the term or vote. The host tracks contact times. -/
def checkLeaderQuorum (state : ReplicaState) (contacts : List UInt64) : ReplicaState :=
  if (activeMembership state).isNone || hasLeaderQuorum state contacts then state
  else { hard := state.hard, role := .follower }

theorem hasLeaderQuorum_keeps_state (state : ReplicaState) (contacts : List UInt64)
    (quorum : hasLeaderQuorum state contacts = true) : checkLeaderQuorum state contacts = state := by
  simp [checkLeaderQuorum, quorum]

theorem checkLeaderQuorum_preserves_hard (state : ReplicaState) (contacts : List UInt64) :
    (checkLeaderQuorum state contacts).hard = state.hard := by
  unfold checkLeaderQuorum
  split <;> rfl

theorem checkLeaderQuorum_steps_down (state : ReplicaState) (contacts : List UInt64) (membership : Membership)
    (active : activeMembership state = some membership)
    (unreachable : hasQuorum membership.configuration contacts.contains = false) :
    (checkLeaderQuorum state contacts).role = .follower := by
  simp [checkLeaderQuorum, hasLeaderQuorum, active, unreachable]

theorem commitAsLeader_monotone (state : ReplicaState) (matchIndex : UInt64 → Nat) (committed : Nat)
    (entries : List (Nat × UInt64)) : committed ≤ commitAsLeader state matchIndex committed entries := by
  cases active : activeMembership state with
  | none => simp [commitAsLeader, active]
  | some membership =>
    simpa [commitAsLeader, active] using
      leaderCommit_monotone membership.configuration matchIndex state.hard.term committed entries

theorem commitAsLeader_has_certificate (state : ReplicaState) (matchIndex : UInt64 → Nat) (committed : Nat)
    (entries : List (Nat × UInt64)) (advanced : committed < commitAsLeader state matchIndex committed entries) :
    ∃ membership, activeMembership state = some membership ∧
      let index := commitAsLeader state matchIndex committed entries
      (index, state.hard.term) ∈ entries ∧ replicated membership.configuration matchIndex index = true := by
  cases active : activeMembership state with
  | none => simp [commitAsLeader, active] at advanced
  | some membership =>
    rw [commitAsLeader, active] at advanced
    exact ⟨membership, rfl,
      by simpa [commitAsLeader, active] using leaderCommit_has_certificate _ _ _ _ _ advanced⟩

/-- An election on a shared voter side includes a grant from a voter that
matched the commit advance. The match and grant are separate samples. -/
theorem commitAsLeader_intersects_election (state : ReplicaState) (membership : Membership)
    (active : activeMembership state = some membership) (matchIndex : UInt64 → Nat)
    (committed : Nat) (entries : List (Nat × UInt64)) (advanced : committed < commitAsLeader state matchIndex committed entries)
    (configuration : Configuration) (campaign : Campaign) (voters : List UInt64)
    (commitSide : membership.configuration.HasSide voters) (electionSide : configuration.HasSide voters)
    (won : elected configuration campaign = true) :
    ∃ voter ∈ voters, commitAsLeader state matchIndex committed entries ≤ matchIndex voter ∧
      campaign.votes.contains voter = true := by
  -- Recover the configuration that justified advancing commit. The election uses a majority
  -- on one of the same lists.
  obtain ⟨certified, certActive, _, quorum⟩ := commitAsLeader_has_certificate state matchIndex committed entries advanced
  cases Option.some.inj (certActive.symm.trans active)
  obtain ⟨voter, member, matched, vote⟩ := quorums_intersect_on _ _ voters _ _ commitSide electionSide quorum won
  exact ⟨voter, member, of_decide_eq_true matched, vote⟩

end QuorumKit.Raft
