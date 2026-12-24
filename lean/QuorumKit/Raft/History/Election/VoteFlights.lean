import QuorumKit.Raft.History.Election.CampaignWrite
import QuorumKit.Raft.History.Election.ReplicaBallot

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

namespace QuorumKit.Raft.History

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

private def voteTargets (configuration : Configuration) : List Peer :=
  match configuration with
  | .stable voters => voters.eraseDups
  | .joint oldVoters newVoters => (oldVoters ++ newVoters).eraseDups

private theorem mem_voteTargets (configuration : Configuration) (peer : Peer) :
    peer ∈ voteTargets configuration ↔ isVoter configuration peer = true := by
  cases configuration <;> simp [voteTargets, isVoter]

/-- Queue one vote request per remote voter after the self vote syncs.
Both sides use the same request for a voter in their intersection. The
host gives this batch a fresh name. The ticket also names the voter. -/
def CampaignWrite.voteFlights (result : CampaignWrite) (origin name : Nat) : List VoteFlight :=
  -- Only a live candidate needs to send requests. A single voter can already have won with
  -- its own vote.
  match result.live with
  | some state => match state.role with
    | .candidate configuration campaign =>
      ((voteTargets configuration).filter (· != campaign.candidate)).map fun voter =>
        ⟨⟨origin, name, voter, state.hard.term⟩, campaign.candidate, state.hard.lastLogTerm, state.hard.lastLogIndex⟩
    | _ => []
  | none => []

/-- No request can leave a failed campaign start. The self vote may
still be present on disk after restart. -/
theorem CampaignWrite.failed_voteFlights {state snapshot entries self limit write result}
    (taken : writeCampaign state snapshot entries self limit write = some result) (failed : write ≠ .written)
    (origin name : Nat) : result.voteFlights origin name = [] := by
  simp [voteFlights, writeCampaign_stops taken failed]

/-- A queued vote names the candidate, log tip, and durable term of the
ballot. Its destination is a remote voter in the recovered membership.
This checks the issue step. The transport must still pair the reply. -/
theorem CampaignWrite.voteFlight_source {state snapshot entries self limit write result live origin name flight}
    (taken : writeCampaign state snapshot entries self limit write = some result)
    (running : result.live = some live)
    (issued : flight ∈ result.voteFlights origin name) :
    write = .written ∧ ∃ campaign,
      live.role = .candidate (MembershipLog.recover snapshot entries).configuration campaign ∧
      isVoter (MembershipLog.recover snapshot entries).configuration flight.ticket.voter = true ∧
      flight.ticket.voter ≠ campaign.candidate ∧
      flight.ticket = ⟨origin, name, flight.ticket.voter, result.durable.term⟩ ∧
      flight.request = ⟨campaign.term, campaign.candidate, result.durable.lastLogTerm, result.durable.lastLogIndex⟩ := by
  have durable : result.durable = live.hard := by
    unfold writeCampaign at taken
    cases started : beginCampaign state (MembershipLog.recover snapshot entries).configuration self limit with
    | none => simp [started] at taken
    | some next =>
      cases write <;> simp [started] at taken <;> subst result
      all_goals simp at running
      exact congrArg ReplicaState.hard running
  obtain ⟨synced, campaign, ballot, term, _, _, _, _⟩ := writeCampaign_supports taken running
  rw [voteFlights, running] at issued
  cases role : live.role <;> simp only [role, List.not_mem_nil] at issued
  rename_i configuration candidate
  have same : configuration = (MembershipLog.recover snapshot entries).configuration ∧ candidate = campaign := by
    simpa [role, Role.ballot] using ballot
  obtain ⟨rfl, rfl⟩ := same
  obtain ⟨voter, target, rfl⟩ := List.mem_map.mp issued
  obtain ⟨remote, different⟩ := List.mem_filter.mp target
  exact ⟨synced, candidate, rfl, (mem_voteTargets _ _).mp remote, by simpa using different,
    by rw [durable], by simp only [VoteFlight.request, ← term, durable]⟩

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

    -- A replay would need the same live request a second time. Check the set left by the
    -- first delivery.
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
  obtain ⟨_, ⟨message, atSlot, term, candidate, _⟩, _, _, _⟩ := delivered_grant_was_synced taken sent
  obtain ⟨voter, rfl⟩ := Message.request.inj (Option.some.inj (request.symm.trans atSlot))
  rw [VoteFlight.request] at term candidate
  dsimp at term candidate
  rw [same] at voter term
  rw [voter, term] at ballot
  exact receive_published_grant state taken sent before
    (fun voters old active => (issued flight member voters old active).symm.trans candidate) ballot

/-- Follow the first completed grant in a recovered campaign. The
self vote is already in the grant history. The reply comes from the
request selected at issue time for the synced ballot and voter set. -/
theorem GrantHistory.receive_first_campaign_grant {state snapshot entries self limit result live origin token name
    flight rest cluster after slot write grant configuration campaign}
    (started : writeCampaign state snapshot entries self limit .written = some result)
    (running : result.live = some live)
    (selfGrant : ⟨self, result.durable.term, self⟩ ∈ cluster.grants)
    (consumed : consumeVote origin live.hard.term (result.voteFlights origin name) token = some (flight, rest))
    (request : cluster.network[slot]? = some (.request flight.ticket.voter flight.request))
    (taken : deliverVote cluster slot write = some after)
    (sent : after.network = .grant grant :: cluster.network)
    (ballot : (receiveVoteReply live ⟨token.voter, token.term, grant.term, true⟩).role.ballot =
      some (configuration, campaign)) : Supported after.grants campaign := by
  apply receive_ticketed_grant live consumed ?_ request taken sent ?_ ballot
  · intro issued member voters candidate active
    obtain ⟨_, original, role, _, _, _, source⟩ := result.voteFlight_source started running member
    have same := (Role.candidate.inj (active.symm.trans role)).2
    exact (congrArg VoteRequest.candidate source).trans (congrArg Campaign.candidate same.symm)
  · intro voters candidate active
    obtain ⟨_, original, role, term, _, supported, _, _⟩ := writeCampaign_supports started running
    have same := (Prod.mk.inj (Option.some.inj (active.symm.trans role))).2
    subst candidate
    intro voter counted
    have stored := List.mem_singleton.mp (supported voter counted)
    change { voter := voter, term := original.term, candidate := original.candidate } ∈ cluster.grants
    rw [stored, ← term]
    exact selfGrant

end QuorumKit.Raft.History
