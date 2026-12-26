import QuorumKit.Paxos.History.Ballot
import QuorumKit.Paxos.Native.Ring

/-!
# What did the host leave out of B's packet?

A host with Steve on disk passes a single bit to Lean: do the two
names match? Check that replacing the names with that comparison gives
exactly the same answer as carrying the bytes through the vote rule.
-/

namespace QuorumKit.Paxos.History.Ring
open QuorumKit.Paxos.Ring

/-- The fresh ballot names the same coordinator for every path. The
voters still check the full route before pinning it to their promise. -/
theorem next_coordinator (size peer floor : UInt64) (path : ByteArray)
    (ok : Native.nextBallot size peer floor ≠ 0) :
    let n := Native.nextBallot size peer floor
    (Native.Ring.route size n path).coordinator (Native.Ring.group size) = peer := by
  exact (next_ballot (Native.Ring.group size) size peer
    (by simp [Native.Ring.group, Configuration.majority]) ok).2.2

variable {α : Type} [DecidableEq α]

/-- The host checks the group and authenticates the sender. The saved
promise names the pinned route. Ballot zero represents an empty slot. -/
theorem advance_command (size peer sender : UInt64) (pin : Route) (disk : Disk α)
    (incoming : Packet α) (pinned : disk.pinned = some pin)
    (promised : disk.acceptor.promised = pin.ballot)
    (positive : ∀ vote, disk.acceptor.accepted incoming.slot = some vote → vote.ballot ≠ 0) :
    let old := disk.acceptor.accepted incoming.slot
    let previous := (old.map Vote.ballot).getD 0
    let same := decide (old.map Vote.value = some incoming.vote.value)
    let short : Packet Bool := ⟨incoming.route, incoming.owner, incoming.slot,
      ⟨incoming.vote.ballot, true⟩, incoming.passed⟩
    let fromPeer := if sender == UInt64.ofNat (UInt64.size - 1) then none else some sender
    Native.Ring.advance size peer sender previous same pin short =
      (disk.advance "group" (Native.Ring.group size) peer fromPeer incoming).isSome := by
  dsimp only
  have same (vote : Vote α) : vote = incoming.vote ↔
      vote.ballot = incoming.vote.ballot ∧ vote.value = incoming.vote.value := by
    cases vote
    cases incoming.vote
    simp

  cases found : disk.acceptor.accepted incoming.slot
  case some vote =>
    have nonzero := positive vote found
    simp [Native.Ring.advance, Disk.advance, guard, pinned, promised, Packet.expected,
      Packet.matches, Acceptor.accept, found, nonzero, same]
    repeat' first | rfl | split
  case none =>
    simp [Native.Ring.advance, Disk.advance, guard, pinned, promised, Packet.expected,
      Packet.matches, Acceptor.accept, found]
    repeat' first | rfl | split

end QuorumKit.Paxos.History.Ring
