import QuorumKit.Raft.Configuration

/-!
# Lease timing and elections

A lease needs contact from a quorum. Each contact must keep its voter from
voting until the leader's window ends. See Ongaro's thesis, §6.4, for the
clock requirement on lease-based reads.

The first lemmas use a common elapsed-time scale. The final lemmas compare
elapsed ticks on separate clocks. This model does not define when a contact
is trusted or when an earlier leader gives up its lease.
-/

namespace QuorumKit.Raft

/-- Acknowledging a request after it was sent can cover the leader's
window if the voter waits at least as long on the common time scale. -/
theorem lease_window_covers (sent received leaderWindow voterWindow : Nat)
    (causal : sent ≤ received) (window : leaderWindow ≤ voterWindow) :
    sent + leaderWindow ≤ received + voterWindow :=
  Nat.add_le_add causal window

/-- Count an acknowledged request from its send time. -/
def currentContact (contacts : UInt64 → Option Nat) (now window : Nat) (peer : UInt64) : Bool :=
  match contacts peer with
  | none => false
  | some sent => decide (sent ≤ now ∧ now < sent + window)

/-- Compare elapsed time by subtraction without overflowing the deadline. -/
theorem currentContact_by_elapsed (contacts : UInt64 → Option Nat) (now window : Nat) (peer : UInt64) :
    currentContact contacts now window peer =
      (contacts peer).any (fun sent => decide (sent ≤ now ∧ now - sent < window)) := by
  cases h : contacts peer with
  | none => simp [currentContact, h]
  | some sent =>
    simp only [currentContact, h, Option.any_some, decide_eq_decide]
    omega

/-- No competing election can win while a quorum still guards the lease.
The two configurations must require a majority of a common voter list.
That covers a stable configuration and its adjacent joint configuration
in either direction. -/
theorem lease_delays_election (leader candidate : Configuration) (voters : List UInt64)
    (contacts : UInt64 → Option Nat) (granted : UInt64 → Bool) (voteAfter : UInt64 → Nat)
    (now window : Nat) (leaderSide : leader.HasSide voters) (candidateSide : candidate.HasSide voters)
    (lease : hasQuorum leader (currentContact contacts now window) = true)
    (guard : ∀ peer sent, contacts peer = some sent → sent + window ≤ voteAfter peer)
    (waited : ∀ peer, granted peer = true → voteAfter peer ≤ now) : hasQuorum candidate granted = false := by
  cases won : hasQuorum candidate granted with
  | false => rfl
  | true =>
    -- Pick a voter who helped both the lease and the election. Its promise to wait puts a
    -- lower limit on the time of the election.
    obtain ⟨voter, _, recent, vote⟩ :=
      quorums_intersect_on leader candidate voters _ granted leaderSide candidateSide lease won
    cases time : contacts voter with
    | none => simp [currentContact, time] at recent
    | some sent =>
      have recentTime : sent ≤ now ∧ now < sent + window := by
        simpa [currentContact, time] using recent
      have expired := Nat.le_trans (guard voter sent time) (waited voter vote)
      exact (Nat.not_lt_of_ge expired recentTime.2).elim

/-- A voter can use a fresh wait on reopen without recovering the receipt
clock value. Each wait starts at the original receipt or later. The
reopened voter must wait at least the full leader window on the common
time scale. -/
theorem lease_delays_election_after_reopen (leader candidate : Configuration) (voters : List UInt64)
    (contacts : UInt64 → Option Nat) (granted : UInt64 → Bool) (guardFrom guardWindow : UInt64 → Nat)
    (now window : Nat) (leaderSide : leader.HasSide voters) (candidateSide : candidate.HasSide voters)
    (lease : hasQuorum leader (currentContact contacts now window) = true)
    (received : ∀ peer sent, contacts peer = some sent → ∃ receipt, sent ≤ receipt ∧ receipt ≤ guardFrom peer)
    (duration : ∀ peer, window ≤ guardWindow peer)
    (waited : ∀ peer, granted peer = true → guardFrom peer + guardWindow peer ≤ now) :
    hasQuorum candidate granted = false := by
  apply lease_delays_election leader candidate voters contacts granted
    (fun peer => guardFrom peer + guardWindow peer) now window leaderSide candidateSide lease _ waited
  intro peer sent ack

  -- The leader starts its timer on send. The voter starts waiting on receipt. Network delay
  -- moves the voter's deadline later.
  obtain ⟨receipt, causal, startsAfter⟩ := received peer sent ack
  exact lease_window_covers sent (guardFrom peer) window (guardWindow peer)
    (Nat.le_trans causal startsAfter) (duration peer)

/-- Compare elapsed ticks without synchronizing the clocks. The leader's
minimum tick rate and the voter's maximum tick rate use the same units.
The caller allows for clock granularity in the scaled error term. -/
theorem voter_waits_through_leader_window (leaderTicks voterTicks leaderWindow voterWindow : Nat)
    (leaderMinRate voterMaxRate clockError : Nat) (positive : 0 < voterMaxRate)
    (elapsed : voterTicks * leaderMinRate ≤ leaderTicks * voterMaxRate + clockError)
    (windows : leaderWindow * voterMaxRate + clockError ≤ voterWindow * leaderMinRate)
    (active : leaderTicks < leaderWindow) : voterTicks < voterWindow := by
  apply Nat.lt_of_not_ge
  intro expired
  have below := Nat.add_lt_add_right (Nat.mul_lt_mul_of_pos_right active positive) clockError
  exact (Nat.not_lt_of_ge (Nat.mul_le_mul_right leaderMinRate expired))
    (Nat.lt_of_lt_of_le (Nat.lt_of_le_of_lt elapsed below) windows)

/-- Election exclusion using elapsed ticks on separate clocks. Each inserted
contact records elapsed leader ticks from send. Voter ticks count from receipt
or a later restart. Both measurements refer to the same observation instant. -/
theorem lease_delays_election_on_local_clocks (leader candidate : Configuration) (voters : List UInt64)
    (contactTicks : UInt64 → Option Nat) (voterTicks voterWindow voterMaxRate clockError : UInt64 → Nat)
    (granted : UInt64 → Bool) (leaderWindow leaderMinRate : Nat)
    (leaderSide : leader.HasSide voters) (candidateSide : candidate.HasSide voters)
    (lease : hasQuorum leader (fun peer => (contactTicks peer).any (fun ticks => decide (ticks < leaderWindow))) = true)
    (positive : ∀ peer, 0 < voterMaxRate peer)
    (elapsed : ∀ peer ticks, contactTicks peer = some ticks →
      voterTicks peer * leaderMinRate ≤ ticks * voterMaxRate peer + clockError peer)
    (windows : ∀ peer, leaderWindow * voterMaxRate peer + clockError peer ≤ voterWindow peer * leaderMinRate)
    (waited : ∀ peer, granted peer = true → voterWindow peer ≤ voterTicks peer) :
    hasQuorum candidate granted = false := by
  cases won : hasQuorum candidate granted with
  | false => rfl
  | true =>
    obtain ⟨peer, _, recent, vote⟩ :=
      quorums_intersect_on leader candidate voters _ granted leaderSide candidateSide lease won
    cases clock : contactTicks peer with
    | none => simp [clock] at recent
    | some ticks =>
      have active : ticks < leaderWindow := by simpa [clock] using recent
      have stillWaiting := voter_waits_through_leader_window ticks (voterTicks peer) leaderWindow
        (voterWindow peer) leaderMinRate (voterMaxRate peer) (clockError peer) (positive peer) (elapsed peer ticks clock)
        (windows peer) active
      exact (Nat.not_lt_of_ge (waited peer vote) stillWaiting).elim

/-- The reading leader can count itself while it has not voted in a
competing election. Every other voter counted by the lease needs a
contact within the leader window. -/
theorem lease_delays_election_with_self (leader candidate : Configuration) (voters : List UInt64)
    (self : UInt64) (contactTicks : UInt64 → Option Nat)
    (voterTicks voterWindow voterMaxRate clockError : UInt64 → Nat)
    (granted : UInt64 → Bool) (leaderWindow leaderMinRate : Nat)
    (leaderSide : leader.HasSide voters) (candidateSide : candidate.HasSide voters)
    (lease : hasQuorum leader (fun peer =>
      decide (peer = self) || (contactTicks peer).any (fun ticks => decide (ticks < leaderWindow))) = true)
    (selfDidNotVote : granted self = false)
    (positive : ∀ peer, 0 < voterMaxRate peer)
    (elapsed : ∀ peer ticks, contactTicks peer = some ticks →
      voterTicks peer * leaderMinRate ≤ ticks * voterMaxRate peer + clockError peer)
    (windows : ∀ peer, leaderWindow * voterMaxRate peer + clockError peer ≤ voterWindow peer * leaderMinRate)
    (waited : ∀ peer, granted peer = true → voterWindow peer ≤ voterTicks peer) :
    hasQuorum candidate granted = false := by
  cases won : hasQuorum candidate granted with
  | false => rfl
  | true =>
    obtain ⟨peer, _, recent, vote⟩ :=
      quorums_intersect_on leader candidate voters _ granted leaderSide candidateSide lease won
    have remote : peer ≠ self := by
      intro same
      subst peer
      simp [selfDidNotVote] at vote
    cases clock : contactTicks peer with
    | none => simp [remote, clock] at recent
    | some ticks =>
      have active : ticks < leaderWindow := by simpa [remote, clock] using recent
      have stillWaiting := voter_waits_through_leader_window ticks (voterTicks peer) leaderWindow
        (voterWindow peer) leaderMinRate (voterMaxRate peer) (clockError peer) (positive peer) (elapsed peer ticks clock)
        (windows peer) active
      exact (Nat.not_lt_of_ge (waited peer vote) stillWaiting).elim

end QuorumKit.Raft
