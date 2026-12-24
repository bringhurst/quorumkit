import QuorumKit.Raft.Configuration

/-!
# Read quorum

A leader can confirm its term for a read with fresh replication replies.
See Ongaro's thesis, §6.4. The time values here order events and need no
clock rate assumption.
-/

namespace QuorumKit.Raft

/-- A fresh contact quorum rules out a higher-term winner before the read
arrived. This uses a shared voter side and assumes that a voter accepts a
leader's append before granting a higher-term vote. The leader must also
have committed an entry in its own term and applied through its read index. -/
theorem read_quorum_excludes_prior_election (leader candidate : Configuration)
    (voters : List UInt64) (received : UInt64 → Option Nat) (granted : UInt64 → Bool)
    (arrived : Nat) (grantedAt : UInt64 → Nat)
    (leaderSide : leader.HasSide voters) (candidateSide : candidate.HasSide voters)
    (quorum : hasQuorum leader (fun peer => (received peer).any (fun time => decide (arrived ≤ time))) = true)
    (ordered : ∀ peer time, received peer = some time → granted peer = true → time < grantedAt peer)
    (prior : ∀ peer, granted peer = true → grantedAt peer ≤ arrived) :
    hasQuorum candidate granted = false := by
  cases won : hasQuorum candidate granted with
  | false => rfl
  | true =>
    -- Pick a voter common to the read and the election. Compare when it heard the read
    -- probe with when it granted the vote.
    obtain ⟨peer, _, fresh, vote⟩ :=
      quorums_intersect_on leader candidate voters _ granted leaderSide candidateSide quorum won
    cases contact : received peer with
    | none => simp [contact] at fresh
    | some time =>
      have inRound : arrived ≤ time := by simpa [contact] using fresh
      have earlier := Nat.lt_of_lt_of_le (ordered peer time contact vote) (prior peer vote)
      exact (Nat.not_lt_of_ge inRound earlier).elim

/-- A successful read quorum can count the reading leader. Each remote
contact records the term before accepting its append. Each higher-term
vote records the term after granting the vote. The samples are ordered by
event, so the argument needs no shared clock or timing window. -/
theorem read_quorum_excludes_prior_election_by_term (leader candidate : Configuration)
    (voters : List UInt64) (self : UInt64) (received : UInt64 → Option Nat)
    (granted : UInt64 → Bool) (arrived : Nat) (grantedAt : UInt64 → Nat)
    (termAt : UInt64 → Nat → UInt64) (leaderTerm candidateTerm : UInt64)
    (leaderSide : leader.HasSide voters) (candidateSide : candidate.HasSide voters)
    (quorum : hasQuorum leader (fun peer =>
      decide (peer = self) || (received peer).any (fun time => decide (arrived ≤ time))) = true)
    (higher : leaderTerm < candidateTerm)
    (monotone : ∀ peer first last, first ≤ last → termAt peer first ≤ termAt peer last)
    (selfTerm : termAt self arrived ≤ leaderTerm)
    (accepted : ∀ peer time, received peer = some time → termAt peer time ≤ leaderTerm)
    (recorded : ∀ peer, granted peer = true → candidateTerm ≤ termAt peer (grantedAt peer))
    (prior : ∀ peer, granted peer = true → grantedAt peer ≤ arrived) :
    hasQuorum candidate granted = false := by
  cases won : hasQuorum candidate granted with
  | false => rfl
  | true =>
    -- This time the voter's term at contact tells us whether it could already have voted in
    -- the higher term.
    obtain ⟨peer, _, fresh, vote⟩ :=
      quorums_intersect_on leader candidate voters _ granted leaderSide candidateSide quorum won
    have impossible (time : Nat) (before : grantedAt peer ≤ time)
        (term : termAt peer time ≤ leaderTerm) : False :=
      (UInt64.not_le.mpr higher) (UInt64.le_trans (recorded peer vote)
        (UInt64.le_trans (monotone peer _ _ before) term))
    by_cases isSelf : peer = self
    · subst peer
      exact (impossible arrived (prior self vote) selfTerm).elim
    · cases contact : received peer with
      | none => simp [isSelf, contact] at fresh
      | some time =>
        have inRound : arrived ≤ time := by simpa [isSelf, contact] using fresh
        exact (impossible time (Nat.le_trans (prior peer vote) inRound) (accepted peer time contact)).elim

end QuorumKit.Raft
