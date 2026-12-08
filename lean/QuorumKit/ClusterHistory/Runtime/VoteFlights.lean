import QuorumKit.ClusterHistory.Runtime.ReplicaBallot

/-!
# Match a vote reply to its request

Each outbound vote carries a ticket for the sending driver and the
requested voter. Completion must find that ticket in the current term.
It removes the ticket before delivering the reply to the replica core.
A transport failure consumes the ticket the same way.

The model uses fresh names for ticket identity. The host must route the
reply from the RPC that carried the request and deliver the recorded
vote from that request. Pre-votes use a separate round and do not make
durable grants.
-/

namespace QuorumKit.ClusterHistory

structure VoteTicket where
  origin : Nat
  name : Nat
  voter : Peer
  term : UInt64
  deriving DecidableEq

structure VoteFlight where
  ticket : VoteTicket
  candidate : Peer
  lastLogTerm : UInt64
  lastLogIndex : UInt64

def VoteFlight.request (flight : VoteFlight) : VoteRequest :=
  ⟨flight.ticket.term, flight.candidate, flight.lastLogTerm, flight.lastLogIndex⟩

/-- Model the pending requests of one ballot. A new ballot replaces
this list. A reopened driver has a different origin. -/
def consumeVote (origin : Nat) (term : UInt64) (pending : List VoteFlight) (token : VoteTicket) :
    Option (VoteFlight × List VoteFlight) := do
  if token.origin ≠ origin ∨ token.term ≠ term then none else
    let flight ← pending.find? (fun flight => flight.ticket == token)
    some (flight, pending.filter (fun other => other.ticket != token))

/-- A completion names an issued request and removes its ticket. -/
theorem consumeVote_matches {origin term pending token flight rest}
    (taken : consumeVote origin term pending token = some (flight, rest)) :
    flight ∈ pending ∧ flight.ticket = token ∧ token.origin = origin ∧ token.term = term ∧
      ∀ other ∈ rest, other.ticket ≠ token := by
  unfold consumeVote at taken
  split at taken
  · contradiction
  · rename_i current
    cases found : pending.find? (fun item => item.ticket == token) with
    | none => simp [found] at taken
    | some item =>
      simp only [found] at taken
      obtain ⟨rfl, rfl⟩ := taken
      have matched : (flight.ticket == token) = true :=
        List.find?_some (p := fun item : VoteFlight => item.ticket == token) found
      refine ⟨List.mem_of_find?_eq_some found, beq_iff_eq.mp matched, ?_, ?_, ?_⟩
      · exact Decidable.byContradiction (fun different => current (.inl different))
      · exact Decidable.byContradiction (fun different => current (.inr different))
      · intro other member
        simpa using (List.mem_filter.mp member).2

/-- An old callback cannot consume the same ticket a second time unless
someone adds it back to the pending requests. -/
theorem consumeVote_no_replay {origin term pending token flight rest}
    (taken : consumeVote origin term pending token = some (flight, rest)) :
    consumeVote origin term rest token = none := by
  cases replay : consumeVote origin term rest token with
  | none => rfl
  | some result =>
    obtain ⟨again, remaining⟩ := result
    obtain ⟨member, same, _⟩ := consumeVote_matches replay
    exact ((consumeVote_matches taken).2.2.2.2 again member same).elim

/-- A grant returned on the consumed ticket matches the voter, term,
and candidate of the sent request. The send premise pairs the transport
completion with the request that the voter handled. -/
theorem GrantHistory.receive_ticketed_grant {cluster after slot write grant origin pending token flight rest}
    (state : ReplicaState)
    (consumed : consumeVote origin state.hard.term pending token = some (flight, rest))
    (issued : ∀ request ∈ pending, ∀ configuration campaign, state.role = .candidate configuration campaign →
      request.candidate = campaign.candidate)
    (request : cluster.network[slot]? = some (.request flight.ticket.voter flight.request))
    (taken : deliverVote cluster slot write = some after)
    (sent : after.network = .grant grant :: cluster.network)
    (before : ∀ configuration campaign, state.role.ballot = some (configuration, campaign) → Supported cluster.grants campaign)
    {configuration campaign}
    (ballot : (receiveVoteReply state ⟨token.voter, token.term, grant.term, true⟩).role.ballot =
      some (configuration, campaign)) : Supported after.grants campaign := by
  obtain ⟨member, same, _⟩ := consumeVote_matches consumed
  obtain ⟨_, ⟨message, atSlot, term, candidate⟩, _, _, _⟩ := delivered_grant_was_synced taken sent
  obtain ⟨voter, rfl⟩ := Message.request.inj (Option.some.inj (request.symm.trans atSlot))
  rw [VoteFlight.request] at term candidate
  dsimp at term candidate
  rw [same] at voter term
  rw [voter, term] at ballot
  exact receive_published_grant state taken sent before
    (fun voters old active => (issued flight member voters old active).symm.trans candidate) ballot

end QuorumKit.ClusterHistory
