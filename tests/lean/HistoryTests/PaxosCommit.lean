import QuorumKit.AtomicCommit.History.Replicated
import QuorumKit.HistoryChecks.Consensus
import QuorumKit.Paxos.History.Consensus

/-!
# Which promise lets east go home?

A and B saved west's prepare vote. C has an empty disk. A stops.
The new leader asks B and C. Check which vote it can propose for
west and what happens in an empty slot for east.
-/

namespace HistoryTests.PaxosCommit
open QuorumKit AtomicCommit

/-- For each participant run a separate instance of Paxos. The host
checks the first proposal and every fresh recovery input. -/
theorem fromPaxos {transaction : Transaction} {ready : Nat → Prop} {slots : History.Slots}
    {quorum : Paxos.Configuration} {state : Nat → Paxos.History.State Reply}
    (run : ∀ group, Paxos.History.Reached quorum (state group))
    (heard : ∀ group, Specification.Announcements (Paxos.History.Evidence quorum (state group) 1) (slots group))
    (checked : ∀ group reply, (run group).execution.Offered 1 reply → History.Allowed transaction ready group reply) :
    History.Evidence transaction ready (History.Learned transaction slots) := by
  apply History.paxosCommit
  intro group _
  have agreement := (run group).consensus (heard group)
  exact ⟨agreement.integrity, fun _ mem => agreement.validity (checked group) mem, agreement.agreement⟩

private def transaction : Transaction := ⟨41, [7, 8]⟩
private def prepared : Participant := { vote := some .prepared }
private def west := Reply.mk transaction 7 .prepared
private def east := Reply.mk transaction 8 .prepared
private def quorum := Paxos.Configuration.majority [1, 2, 3]

private def recover (group : Nat) (previous : Option (Paxos.Vote Reply)) :=
  Paxos.propose quorum 2 [⟨2, 2, previous⟩, ⟨3, 2, none⟩] (transaction.fallback group)

example : prepared.offer transaction 7 = some west := by decide
example : prepared.offer transaction 9 = none := by decide
example : Participant.offer {} transaction 8 = none := by decide
example : recover 7 (some ⟨1, west⟩) = some ⟨2, west⟩ := by decide
example : recover 8 none = some ⟨2, transaction.fallback 8⟩ := by decide
example : transaction.pick [west, transaction.fallback 8] = some .abort := by decide
example : transaction.propose [west, east] = some ⟨transaction, .commit⟩ := by decide

-- A leader that treats a missing vote as a yes can commit with no east reservation.
example : ¬ History.Allowed transaction (· = 7) 8 east := by
  intro agreement
  exact absurd (agreement.2.2 rfl) (by decide)

-- Both slots can pass the learner check even if the host skipped east's save.
#guard (HistoryChecks.Consensus.check [west] [⟨1, west⟩]).isNone
#guard (HistoryChecks.Consensus.check [east] [⟨1, east⟩]).isNone

example : ¬ Specification.AtomicCommit Outcome.commit transaction.groups (· = 7)
    (fun group => if group = 7 then some .commit else none) := by
  intro safe
  have eastSaved := safe.ready 7 rfl 8 (by decide)
  exact absurd eastSaved (by decide)

-- Two leaders can hear different subsets of the same chosen slots.
example : History.Learned transaction (fun group => [⟨1, transaction.fallback group⟩]) .abort := by
  refine ⟨[transaction.fallback 7], by decide, ?_⟩
  intro reply member
  obtain rfl := List.mem_singleton.mp member
  exact ⟨_, List.mem_singleton_self _, rfl⟩

end HistoryTests.PaxosCommit
