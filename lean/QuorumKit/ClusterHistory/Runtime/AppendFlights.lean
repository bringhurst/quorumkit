import QuorumKit.ClusterHistory.DurableMatches

/-!
# Counting overlapping append replies

One stream sends appends from one leader to one follower. The stream
remembers each request until completion. A success counts the prefix of
that request. The reply does not carry a match index. A rejection only
consumes its request. Starting a new stream drops the old tickets and
starts the scores again at zero.
-/

namespace QuorumKit.ClusterHistory

structure AppendTicket where
  leader : Peer
  follower : Peer
  generation : Nat
  number : Nat

structure AppendFlights where
  leader : Peer
  follower : Peer
  generation : Nat := 0
  term : UInt64 := 0
  lastIssued : Nat := 0
  pending : Nat → Option Append := fun _ => none
  matched : Nat := 0
  lastAck : Nat := 0

/-- A new driver or leadership epoch starts with an empty stream. -/
def AppendFlights.reset (stream : AppendFlights) (term : UInt64) : AppendFlights :=
  { leader := stream.leader, follower := stream.follower, generation := stream.generation + 1, term }

/-- Number the packet as sent. Callers keep the ticket with the RPC. -/
def AppendFlights.issue (stream : AppendFlights) (append : Append) : AppendFlights × AppendTicket :=
  let number := stream.lastIssued + 1
  ({ stream with lastIssued := number, pending := fun id => if id = number then some append else stream.pending id },
    ⟨stream.leader, stream.follower, stream.generation, number⟩)

def AppendFlights.owns (stream : AppendFlights) (ticket : AppendTicket) : Bool :=
  ticket.leader == stream.leader && ticket.follower == stream.follower && ticket.generation == stream.generation

/-- `successTerm` is the term in a successful reply to this ticket. A
rejection or transport failure carries no match. This only tracks scores.
The driver handles probe selection and higher-term replies separately. -/
def AppendFlights.complete (stream : AppendFlights) (ticket : AppendTicket)
    (successTerm : Option UInt64) : AppendFlights × Option Append :=
  if !stream.owns ticket then (stream, none) else
    match stream.pending ticket.number with
    | none => (stream, none)
    | some append =>
      let remaining := { stream with pending := fun id => if id = ticket.number then none else stream.pending id }
      if successTerm = some stream.term ∧ append.term = stream.term ∧
          append.sender = stream.leader ∧ append.recipient = stream.follower then
        ({ remaining with matched := max stream.matched append.through, lastAck := max stream.lastAck ticket.number }, some append)
      else (remaining, none)

theorem AppendFlights.issue_records (stream : AppendFlights) (append : Append) :
    let (next, ticket) := stream.issue append
    next.pending ticket.number = some append := by
  simp [issue]

/-- Issuing another append does not replace the packet for an older ticket. -/
theorem AppendFlights.issue_keeps_pending (stream : AppendFlights) (append : Append) (id : Nat)
    (alreadyIssued : id ≤ stream.lastIssued) : (stream.issue append).1.pending id = stream.pending id := by
  simp [issue, show id ≠ stream.lastIssued + 1 by omega]

/-- A scored reply names its own packet and term, even if more requests
are now pending. Neither score moves back on success. -/
theorem AppendFlights.complete_counts_request {stream : AppendFlights} {ticket : AppendTicket}
    {successTerm : Option UInt64} {append : Append} (counted : (stream.complete ticket successTerm).2 = some append) :
    stream.owns ticket = true ∧ stream.pending ticket.number = some append ∧
      successTerm = some stream.term ∧ append.term = stream.term ∧
      append.sender = stream.leader ∧ append.recipient = stream.follower ∧
      (stream.complete ticket successTerm).1.matched = max stream.matched append.through ∧
      (stream.complete ticket successTerm).1.lastAck = max stream.lastAck ticket.number := by
  by_cases current : stream.owns ticket = true
  · cases queued : stream.pending ticket.number with
    | none => simp [complete, current, queued] at counted
    | some packet =>
      by_cases accepted : successTerm = some stream.term ∧ packet.term = stream.term ∧
          packet.sender = stream.leader ∧ packet.recipient = stream.follower
      · have same : packet = append := by simpa [complete, current, queued, accepted] using counted
        subst packet
        simp [complete, current, queued, accepted]
      · simp [complete, current, queued, accepted] at counted
  · simp [complete, current] at counted

/-- A completion in the current generation retires that ticket. Other
requests can still complete out of order. -/
theorem AppendFlights.complete_retires_ticket (stream : AppendFlights) (ticket : AppendTicket)
    (current : stream.owns ticket = true) (successTerm : Option UInt64) :
    (stream.complete ticket successTerm).1.pending ticket.number = none := by
  cases queued : stream.pending ticket.number with
  | none => simp [complete, current, queued]
  | some append =>
    by_cases accepted : successTerm = some stream.term ∧ append.term = stream.term ∧
        append.sender = stream.leader ∧ append.recipient = stream.follower <;>
      simp [complete, current, queued, accepted]

/-- Completing one request leaves the other requests available. -/
theorem AppendFlights.complete_keeps_other_ticket (stream : AppendFlights) (ticket : AppendTicket)
    (id : Nat) (other : id ≠ ticket.number) (successTerm : Option UInt64) :
    (stream.complete ticket successTerm).1.pending id = stream.pending id := by
  by_cases current : stream.owns ticket = true
  · cases queued : stream.pending ticket.number with
    | none => simp [complete, current, queued]
    | some append =>
      by_cases accepted : successTerm = some stream.term ∧ append.term = stream.term ∧
          append.sender = stream.leader ∧ append.recipient = stream.follower <;>
        simp [complete, current, queued, accepted, other]
  · simp [complete, current]

/-- A late rejection cannot undo a match or a fresh contact. -/
theorem AppendFlights.complete_rejection_keeps_scores (stream : AppendFlights) (ticket : AppendTicket) :
    let after := stream.complete ticket none
    after.1.matched = stream.matched ∧ after.1.lastAck = stream.lastAck ∧ after.2 = none := by
  unfold complete
  split
  · simp
  · split <;> simp

/-- A ticket from another stream cannot consume one of these requests. -/
theorem AppendFlights.complete_ignores_unowned_ticket {stream : AppendFlights} {ticket : AppendTicket}
    (foreignTicket : stream.owns ticket = false) (successTerm : Option UInt64) :
    stream.complete ticket successTerm = (stream, none) := by
  simp [complete, foreignTicket]

/-- Any result for a ticket from the old generation is ignored. This
also applies when reopening in the same durable term. -/
theorem AppendFlights.complete_ignores_other_generation {stream : AppendFlights} {ticket : AppendTicket}
    (stale : ticket.generation ≠ stream.generation) (successTerm : Option UInt64) :
    stream.complete ticket successTerm = (stream, none) := by
  simp [complete, owns, stale]

theorem AppendFlights.complete_after_reset (stream : AppendFlights) (term : UInt64) (number : Nat)
    (successTerm : Option UInt64) :
    (stream.reset term).complete ⟨stream.leader, stream.follower, stream.generation, number⟩ successTerm =
      (stream.reset term, none) := by
  apply complete_ignores_other_generation
  simp [reset]

/-- A delayed success from another term changes neither score. -/
theorem AppendFlights.complete_old_term_keeps_scores (stream : AppendFlights) (ticket : AppendTicket) (term : UInt64)
    (stale : term ≠ stream.term) :
    let after := stream.complete ticket (some term)
    after.1.matched = stream.matched ∧ after.1.lastAck = stream.lastAck ∧ after.2 = none := by
  unfold complete
  split
  · simp
  · split <;> simp [stale]

/-- After the host pairs a successful reply with its send ticket, the
cluster's acknowledgment for that packet certifies the exact counted
prefix. A reply to a different packet cannot certify a larger prefix. -/
theorem AppendFlights.counted_request_is_durable {voters cluster} (reached : StorageReached voters cluster)
    {stream : AppendFlights} {ticket : AppendTicket} {successTerm : Option UInt64} {append : Append}
    (paired : Message.acknowledged append ∈ cluster.network)
    (counted : (stream.complete ticket successTerm).2 = some append)
    (term : (cluster.nodes stream.leader).hard.term = stream.term)
    (live : (cluster.nodes stream.leader).campaign.isSome = true) : StorageMatch voters cluster stream.leader stream.follower append.through := by
  obtain ⟨_, _, _, packetTerm, sender, recipient, _, _⟩ := complete_counts_request counted
  rw [← sender] at term live
  have sameTerm := term.trans packetTerm.symm
  obtain ⟨fits, disk, prior, path, atDisk, prefixAtDisk⟩ := reached.acknowledgment_matches_live_leader append paired sameTerm live
  rw [← sender, ← recipient]
  exact ⟨fits, disk, ⟨prior, path⟩, atDisk.trans sameTerm.symm, prefixAtDisk ▸ List.take_prefix ..⟩

/-- When an earlier score already has a durable write, counting a new
reply leaves the resulting maximum backed by a durable write too. -/
theorem AppendFlights.complete_keeps_durable_match {voters cluster} (reached : StorageReached voters cluster)
    {stream : AppendFlights} {ticket : AppendTicket} {successTerm : Option UInt64} {append : Append}
    (paired : Message.acknowledged append ∈ cluster.network)
    (counted : (stream.complete ticket successTerm).2 = some append)
    (term : (cluster.nodes stream.leader).hard.term = stream.term)
    (live : (cluster.nodes stream.leader).campaign.isSome = true)
    (earlier : StorageMatch voters cluster stream.leader stream.follower stream.matched) :
    StorageMatch voters cluster stream.leader stream.follower (stream.complete ticket successTerm).1.matched := by
  obtain ⟨_, _, _, _, _, _, scored, _⟩ := complete_counts_request counted
  rw [scored]
  rcases Nat.le_total stream.matched append.through with newer | older
  · rw [Nat.max_eq_right newer]
    exact counted_request_is_durable reached paired counted term live
  · rw [Nat.max_eq_left older]
    exact earlier

end QuorumKit.ClusterHistory
