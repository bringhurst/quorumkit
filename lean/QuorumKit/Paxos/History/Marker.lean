import QuorumKit.Paxos.Entry
import QuorumKit.Paxos.History.Delivery

/-!
# Could this be yesterday's read?

A is about to mark slot 7 in ballot 4. Could C have already printed that
marker? Follow C's vote back through every takeover. The first owner had
to save the marker in slot 7 at A. A still has an empty slot there.

This argument uses the complete disk history. Deleting a vote would need
a different test for an unused slot.
-/

namespace QuorumKit.Paxos.History
open State

/-- Specialize the usual steps to a tagged log. A fresh marker carries
this ballot. Recovery can adopt any marker the prepare rule selects. -/
inductive Tagged {α : Type} [DecidableEq α] (group : Configuration) : State (Entry α) → Prop where
  | start (valid : group.valid = true) : Tagged group {}
  | keep {before after} (prior : Tagged group before) (event : Step group before after)
      (same : ∀ p, (after.logs p).votes = (before.logs p).votes) : Tagged group after
  | accept {before} (prior : Tagged group before) (peer : Peer) (s : Slot) (v : Vote (Entry α))
      (disk : Acceptor (Entry α)) (member : peer ∈ group.peers) (sent : before.Issued group s v)
      (saved : (before.logs peer).disk.accept s v = some disk) :
      Tagged group (before.vote peer s v disk)
  | issue {before} (prior : Tagged group before) (s : Slot) (v : Vote (Entry α))
      (disk : Acceptor (Entry α)) (rows : Replies (Entry α)) (fresh : Entry α)
      (positive : 0 < s) (leader : before.phase (owner group v.ballot) = .leading v.ballot rows)
      (allowed : Entry.fresh v.ballot fresh = true)
      (selected : propose group v.ballot (project rows v.ballot s) fresh = some v)
      (saved : (before.logs (owner group v.ballot)).disk.accept s v = some disk) :
      Tagged group (before.vote (owner group v.ballot) s v disk)

namespace Tagged

variable {α : Type} [DecidableEq α] {group : Configuration} {state : State (Entry α)}

theorem reached (run : Tagged group state) : Reached group state := by
  induction run with
  | start valid => exact .start valid
  | keep _ event _ ih => exact .step ih event
  | accept _ peer s v disk member sent saved ih =>
    exact .step ih (.accept peer s v disk member sent saved)
  | issue _ s v disk rows fresh positive leader _ selected saved ih =>
    exact .step ih (.issue s v disk rows fresh positive leader selected saved)

/-- Promises, freezes and restarts leave the list of votes alone. -/
theorem promise (run : Tagged group state) (peer : Peer) (b : Ballot) (disk : Acceptor (Entry α))
    (member : peer ∈ group.peers)
    (sent : peer = owner group b ∨ ∃ image, (b, image) ∈ (state.logs (owner group b)).promises)
    (saved : (state.logs peer).disk.prepare b = some disk) :
    Tagged group (state.promise group peer b disk) := by
  refine .keep run (.promise peer b disk member sent saved) ?_
  intro p
  simp [State.promise]
  split <;> simp_all

/-- A later owner can change the ballot on a vote. The origin inside
its marker still leads us to the first owner's save in this slot. -/
theorem origin (run : Tagged group state) {p s v b}
    (saved : (s, v) ∈ (state.logs p).votes) (marker : v.value = .barrier b) :
    state.Issued group s ⟨b, .barrier b⟩ := by
  induction run generalizing p s v with
  | start => contradiction
  | keep _ event same ih =>
    rw [same] at saved
    exact event.votes _ (ih saved marker)
  | @accept before _ peer i w disk member sent persisted ih =>
    have event := Step.accept (group := group) (state := before) peer i w disk member sent persisted
    apply event.votes
    rcases saved_vote saved with old | ⟨rfl, rfl⟩
    · exact ih old marker
    · exact ih sent marker
  | @issue before prior i w disk rows fresh positive leader allowed selected persisted ih =>
    have event := Step.issue (group := group) (state := before) i w disk rows fresh
      positive leader selected persisted
    rcases saved_vote saved with old | ⟨rfl, rfl⟩
    · exact event.votes _ (ih old marker)
    rcases proposal_value selected with new | ⟨r, member, earlier, occupied, equal⟩
    · rw [← new, marker] at allowed
      have same : b = v.ballot := by simpa [Entry.fresh] using allowed
      subst b
      rw [← marker]
      simp [Issued, vote]
    · obtain ⟨row, present, rfl⟩ := List.mem_map.mp member
      have reply := prior.reached.frozen leader row present
      have record := (prior.reached.recorded row.1).report reply
      have old := (record.origin s earlier occupied).1
      exact event.votes _ (ih old (equal.symm.trans marker))

end Tagged
end QuorumKit.Paxos.History
