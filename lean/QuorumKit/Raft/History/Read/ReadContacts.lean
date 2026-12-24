import QuorumKit.Raft.History.Model.VoteHistory
import QuorumKit.Raft.History.Log.WriteIndexes

/-!
# Fresh append contacts

A current-term reply from a request sent after invocation can confirm the
reading leader's term. Its follower had to write the term before sending
the reply. A voter that granted a higher term before invocation cannot
provide such a reply. The path uses storage history so this also holds
through interrupted appends and restart.
-/

namespace QuorumKit.Raft.History

def AppendSentSince (voters : List Peer) (arrived sent : Cluster) (append : Append) : Prop :=
  ∃ sending prev count, StorageContinues voters arrived sending ∧
    step voters sending (.sendAppend append.sender append.recipient prev count) = some sent ∧
    sent.network.head? = some (.append append)

def AppendAcceptedSince (voters : List Peer) (sent written : Cluster) (append : Append) : Prop :=
  ∃ receiving slot, StorageContinues voters sent receiving ∧ receiving.network[slot]? = some (.append append) ∧
    (receiving.nodes append.recipient).online = true ∧ ((receiving.nodes append.recipient).planReceive append).2.isSome ∧
    step voters receiving (.append slot) = some written

def AppendCountedBy (voters : List Peer) (written checked : Cluster) (append : Append) : Prop :=
  ∃ counting counted slot, StorageContinues voters written counting ∧
    counting.network[slot]? = some (.acknowledged append) ∧ (counting.nodes append.sender).canCountAppendReply voters append ∧
    step voters counting (.appendReply slot) = some counted ∧ StorageContinues voters counted checked

/-- The send, acceptance, and counted reply for one packet in the read's
interval. The host pairs the completion with this send, including when
requests have identical contents. -/
def FreshAppendTrace (voters : List Peer) (arrived checked : Cluster)
    (leader voter : Peer) (term : UInt64) (append : Append) : Prop :=
  ∃ sent written, append.sender = leader ∧ append.recipient = voter ∧ append.term = term ∧
    AppendSentSince voters arrived sent append ∧ AppendAcceptedSince voters sent written append ∧
    AppendCountedBy voters written checked append

def FreshAppendContact (voters : List Peer) (arrived checked : Cluster) (leader voter : Peer) (term : UInt64) : Prop :=
  ∃ append, FreshAppendTrace voters arrived checked leader voter term append

theorem FreshAppendTrace.extend {voters arrived checked later leader voter term packet}
    (trace : FreshAppendTrace voters arrived checked leader voter term packet)
    (more : StorageContinues voters checked later) : FreshAppendTrace voters arrived later leader voter term packet := by
  obtain ⟨sent, written, sender, recipient, sameTerm, send, accept, counting, counted, slot, afterWrite,
    queued, active, complete, rest⟩ := trace
  exact ⟨sent, written, sender, recipient, sameTerm, send, accept, counting, counted, slot, afterWrite,
    queued, active, complete, rest.trans more⟩

private theorem FreshAppendContact.accepted_term {voters arrived checked leader voter term}
    (contact : FreshAppendContact voters arrived checked leader voter term) :
    ∃ written, StorageContinues voters arrived written ∧ (written.nodes voter).hard.term = term := by
  obtain ⟨append, sent, written, _, recipient, termEq, sentSince, acceptedSince, _⟩ := contact
  obtain ⟨sending, prev, count, afterInvocation, send, _⟩ := sentSince
  obtain ⟨receiving, slot, afterSend, queued, online, planned, delivered⟩ := acceptedSince
  have recipientStep : step voters receiving (.append slot) = some (receiving.handleAppend append) := by
    simp [step, queued, online]
  cases Option.some.inj (delivered.symm.trans recipientStep)
  have path := ((afterInvocation.next (.sendAppend append.sender append.recipient prev count) send).trans afterSend).next
    (.append slot) delivered
  obtain ⟨edit, received⟩ := Option.isSome_iff_exists.mp planned
  refine ⟨_, path, ?_⟩

  -- Acceptance tells us which term the follower recorded. This is the fact we need when
  -- comparing the contact to a vote.
  have recorded := Node.receiveAppend_accepted_term received
  simpa [Cluster.handleAppend, Cluster.update, recipient, termEq] using recorded

/-- In the fixed voter model, fresh successful appends exclude a winner
in a higher term at invocation. The leader may count itself in the quorum.
This establishes authority for a read round. Choosing and applying the
read index still need their own argument. -/
theorem StorageReached.fresh_contacts_exclude_prior_winner {voters arrived checked leader term}
    (reached : StorageReached voters arrived) (self : (arrived.nodes leader).hard.term = term)
    (contacts : Peer → Bool) (quorum : hasQuorum (.stable voters) contacts = true)
    (fresh : ∀ voter, contacts voter = true → voter = leader ∨ FreshAppendContact voters arrived checked leader voter term)
    (campaign : Campaign) (won : campaign ∈ arrived.winners) : campaign.term ≤ term := by
  obtain ⟨elected, grants⟩ := reached.winning_campaign_has_grants campaign won
  obtain ⟨voter, _, heard, voted⟩ := Foundation.majorities_intersect voters contacts _ quorum elected
  have durable := reached.grant_term_le_disk (grants voter (List.contains_iff_mem.mp voted))
  rcases fresh voter heard with rfl | contact
  · exact self ▸ durable
  · obtain ⟨accepted, later, recorded⟩ := contact.accepted_term
    exact recorded ▸ UInt64.le_trans durable (later.term_monotone voter)

end QuorumKit.Raft.History
