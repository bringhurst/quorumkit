import QuorumKit.Quorum

/-!
# Lease timing and elections

A lease needs contact from a quorum. Each contact must keep its voter from
voting until the leader's window ends. See Ongaro's thesis, §6.4, for the
clock requirement on lease-based reads.

Times here use a common elapsed-time scale. A host with separate clocks
must establish the timing inequalities. This model does not define when
a contact is trusted or when an earlier leader gives up its lease.
-/

namespace QuorumKit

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
  obtain ⟨receipt, causal, startsAfter⟩ := received peer sent ack
  exact lease_window_covers sent (guardFrom peer) window (guardWindow peer)
    (Nat.le_trans causal startsAfter) (duration peer)

end QuorumKit
