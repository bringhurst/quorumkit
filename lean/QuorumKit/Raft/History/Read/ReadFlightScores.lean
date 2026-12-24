import QuorumKit.Raft.History.Read.ReadContacts
import QuorumKit.Raft.History.Replication.AppendFlights

/-!
# Fresh contacts from append scores

At the start of a read round, the driver samples the last issued number.
A later completion can contribute only when its own ticket was issued
above that fence. The maximum contact number keeps the send and reply
for that ticket even if the last reply to arrive was for an older one.
-/

namespace QuorumKit.Raft.History

/-- Track sends with their ticket numbers. The host's pairing connects a
completion to its send even when two packets have the same contents. -/
structure AppendFlights.ContactsAfter (stream : AppendFlights) (fence : Nat)
    (sent counted : Nat → Append → Prop) : Prop where
  pending : ∀ {number packet}, fence < number → stream.pending number = some packet → sent number packet
  contact : fence < stream.lastAck → ∃ packet, counted stream.lastAck packet

/-- An issued ticket from before invocation cannot count in this round. -/
theorem AppendFlights.contacts_at_fence {stream : AppendFlights} (numbers : stream.IssuedNumbers)
    {fence : Nat} (sampled : stream.lastIssued ≤ fence) (sent counted : Nat → Append → Prop) :
    stream.ContactsAfter fence sent counted := by
  constructor
  · intro _ _ newer pending
    exact (Nat.not_lt_of_ge (Nat.le_trans (numbers.2 pending) sampled) newer).elim
  · intro newer
    exact (Nat.not_lt_of_ge (Nat.le_trans numbers.1 sampled) newer).elim

theorem AppendFlights.issueAt_contacts {stream : AppendFlights} {fence : Nat} {sent counted : Nat → Append → Prop}
    (contacts : stream.ContactsAfter fence sent counted) (number : Nat) (packet : Append)
    (fresh : stream.lastIssued < number) (sentNow : fence < number → sent number packet) :
    (stream.issueAt number packet fresh).1.ContactsAfter fence sent counted := by
  refine ⟨?_, contacts.contact⟩
  intro id existing later pending
  by_cases same : id = number
  · subst id
    have samePacket : packet = existing := by simpa [issueAt] using pending
    exact samePacket ▸ sentNow later
  · exact contacts.pending later (by simpa [issueAt, same] using pending)

/-- Counting a reply can move the contact score forward only with the
send and acceptance of the newly counted ticket. The match score can
refer to a different request. -/
theorem AppendFlights.complete_contacts {stream : AppendFlights} {fence : Nat} {sent counted : Nat → Append → Prop}
    (contacts : stream.ContactsAfter fence sent counted) (ticket : AppendTicket) (result : Option UInt64)
    (paired : ∀ {packet}, (stream.complete ticket result).2 = some packet →
      sent ticket.number packet → counted ticket.number packet) :
    (stream.complete ticket result).1.ContactsAfter fence sent counted := by
  refine ⟨fun later pending => contacts.pending later (complete_pending_subset pending), ?_⟩
  cases settled : (stream.complete ticket result).2 with
  | none =>
    rw [(complete_unscored_keeps_scores settled).2]
    exact contacts.contact
  | some packet =>
    obtain ⟨_, pending, _, _, _, _, _, acknowledged⟩ := complete_counts_request settled
    rw [acknowledged]

    -- Replies can arrive out of order. Only a higher ticket changes which acknowledgment we
    -- need to explain.
    by_cases later : stream.lastAck < ticket.number
    · rw [Nat.max_eq_right (Nat.le_of_lt later)]
      exact fun afterFence => ⟨packet, paired settled (contacts.pending afterFence pending)⟩
    · rw [Nat.max_eq_left (Nat.le_of_not_gt later)]
      exact contacts.contact

theorem AppendFlights.ContactsAfter.extend {voters arrived checked later leader peer term stream fence sent}
    (contacts : AppendFlights.ContactsAfter stream fence sent
      (fun _ packet => FreshAppendTrace voters arrived checked leader peer term packet))
    (more : StorageContinues voters checked later) : stream.ContactsAfter fence sent
      (fun _ packet => FreshAppendTrace voters arrived later leader peer term packet) := by
  refine ⟨contacts.pending, ?_⟩
  intro afterFence
  obtain ⟨packet, trace⟩ := contacts.contact afterFence
  exact ⟨packet, trace.extend more⟩

/-- A successful check of the contact scores is a quorum of sends,
acceptances, and counted replies after invocation, or the leader itself. -/
theorem append_scores_confirm_read {voters arrived checked leader term fence}
    {sent : Peer → Nat → Append → Prop} (streams : Peer → AppendFlights)
    (contacts : ∀ peer, (streams peer).ContactsAfter fence (sent peer)
      (fun _ packet => FreshAppendTrace voters arrived checked leader peer term packet))
    (quorum : hasQuorum (.stable voters) (fun peer => decide (peer = leader ∨ fence < (streams peer).lastAck)) = true) :
    ∃ heard : Peer → Bool, hasQuorum (.stable voters) heard = true ∧
      ∀ peer, heard peer = true → peer = leader ∨ FreshAppendContact voters arrived checked leader peer term := by
  refine ⟨fun peer => decide (peer = leader ∨ fence < (streams peer).lastAck), quorum, ?_⟩
  intro peer fresh
  rcases of_decide_eq_true fresh with self | replied
  · exact Or.inl self
  · exact Or.inr ((contacts peer).contact replied)

end QuorumKit.Raft.History
