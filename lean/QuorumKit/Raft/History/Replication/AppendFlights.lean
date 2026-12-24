import QuorumKit.Raft.History.Replication.DurableMatches

/-!
# Counting overlapping append replies

One stream sends appends from one leader to one follower. The stream
remembers each request until completion. A success counts the prefix of
that request. The reply does not carry a match index. A rejection only
consumes its request. Starting a new stream drops the old tickets and
starts the scores again at zero.
-/

namespace QuorumKit.Raft.History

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

/-- Number the packet as sent. A driver can share its counter across
followers, so each follower can see gaps in its ticket numbers. -/
def AppendFlights.issueAt (stream : AppendFlights) (number : Nat) (append : Append)
    (_fresh : stream.lastIssued < number) : AppendFlights × AppendTicket :=
  ({ stream with lastIssued := number, pending := fun id => if id = number then some append else stream.pending id },
    ⟨stream.leader, stream.follower, stream.generation, number⟩)

/-- Issue the next ticket on a single stream. -/
def AppendFlights.issue (stream : AppendFlights) (append : Append) : AppendFlights × AppendTicket :=
  stream.issueAt (stream.lastIssued + 1) append (Nat.lt_succ_self _)

def AppendFlights.owns (stream : AppendFlights) (ticket : AppendTicket) : Bool :=
  ticket.leader == stream.leader && ticket.follower == stream.follower && ticket.generation == stream.generation

/-- `successTerm` is the term in a successful reply to this ticket. A
rejection or transport failure carries no match. This only tracks scores.
The driver handles probe selection and higher-term replies separately. -/
def AppendFlights.complete (stream : AppendFlights) (ticket : AppendTicket)
    (successTerm : Option UInt64) : AppendFlights × Option Append :=
  -- First check the owner. A ticket number can appear again in another stream.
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
  simp [issue, issueAt]

/-- Issuing another append does not replace the packet for an older ticket. -/
theorem AppendFlights.issue_keeps_pending (stream : AppendFlights) (append : Append) (id : Nat)
    (alreadyIssued : id ≤ stream.lastIssued) : (stream.issue append).1.pending id = stream.pending id := by
  simp [issue, issueAt, show id ≠ stream.lastIssued + 1 by omega]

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

/-- Completion removes a ticket or leaves it alone. It cannot create a
pending packet or change the packet under an existing number. -/
theorem AppendFlights.complete_pending_subset {stream : AppendFlights} {ticket : AppendTicket}
    {result : Option UInt64} {number : Nat} {packet : Append}
    (pending : (stream.complete ticket result).1.pending number = some packet) :
    stream.pending number = some packet := by
  by_cases same : number = ticket.number
  · subst number
    by_cases owns : stream.owns ticket = true
    · rw [stream.complete_retires_ticket ticket owns result] at pending
      cases pending
    · simpa [complete, show stream.owns ticket = false from Bool.eq_false_iff.mpr owns] using pending
  · rwa [stream.complete_keeps_other_ticket ticket number same result] at pending

/-- Only scored appends change a contact or match score. -/
theorem AppendFlights.complete_unscored_keeps_scores {stream : AppendFlights} {ticket : AppendTicket}
    {result : Option UInt64} (unscored : (stream.complete ticket result).2 = none) :
    (stream.complete ticket result).1.matched = stream.matched ∧
      (stream.complete ticket result).1.lastAck = stream.lastAck := by
  unfold complete at unscored
  split at unscored <;> rename_i owned
  · simp [complete, owned]
  · split at unscored <;> rename_i queued
    · simp [complete, owned, queued]
    · split at unscored
      · cases unscored
      · rename_i rejected
        simp [complete, owned, queued, rejected]

/-- Pending tickets and the contact score use numbers that have already
been issued. -/
def AppendFlights.IssuedNumbers (stream : AppendFlights) : Prop :=
  stream.lastAck ≤ stream.lastIssued ∧
    ∀ {id packet}, stream.pending id = some packet → id ≤ stream.lastIssued

theorem AppendFlights.reset_numbers (stream : AppendFlights) (term : UInt64) : (stream.reset term).IssuedNumbers := by
  simp [reset, IssuedNumbers]

theorem AppendFlights.issueAt_numbers {stream : AppendFlights} (numbers : stream.IssuedNumbers) (number : Nat)
    (append : Append) (fresh : stream.lastIssued < number) : (stream.issueAt number append fresh).1.IssuedNumbers := by
  refine ⟨Nat.le_trans numbers.1 (Nat.le_of_lt fresh), ?_⟩
  intro id packet pending
  by_cases same : id = number
  · exact Nat.le_of_eq same
  · have previous : stream.pending id = some packet := by simpa [issueAt, same] using pending
    exact Nat.le_trans (numbers.2 previous) (Nat.le_of_lt fresh)

theorem AppendFlights.complete_lastIssued (stream : AppendFlights) (ticket : AppendTicket) (result : Option UInt64) :
    (stream.complete ticket result).1.lastIssued = stream.lastIssued := by
  unfold complete
  split <;> try rfl
  split <;> try rfl
  split <;> rfl

theorem AppendFlights.complete_numbers {stream : AppendFlights} (numbers : stream.IssuedNumbers) (ticket : AppendTicket)
    (result : Option UInt64) : (stream.complete ticket result).1.IssuedNumbers := by
  constructor
  · rw [complete_lastIssued]
    cases settled : (stream.complete ticket result).2 with
    | none =>
      rw [(complete_unscored_keeps_scores settled).2]
      exact numbers.1
    | some packet =>
      obtain ⟨_, pending, _, _, _, _, _, acknowledged⟩ := complete_counts_request settled
      rw [acknowledged]
      exact Nat.max_le.mpr ⟨numbers.1, numbers.2 pending⟩
  · intro _ _ pending
    rw [complete_lastIssued]
    exact numbers.2 (complete_pending_subset pending)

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
  -- Recover the term and both endpoints from the request that earned this acknowledgment.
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

end QuorumKit.Raft.History
