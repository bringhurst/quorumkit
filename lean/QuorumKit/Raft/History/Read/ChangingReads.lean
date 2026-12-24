import QuorumKit.Raft.History.Membership.ChangingVoters
import QuorumKit.Raft.History.Read.ReadFlightScores

/-!
# Fresh reads with changing voters

A read counts append tickets issued above its fence. A successful
completion links the ticket to a receiver that wrote the reader's
term. The shared majority side with a higher win rules out that win
at invocation.
-/

namespace QuorumKit.Raft.History.Changing

def AppendSentSince (rules : Rules) (arrived sent : Run) (append : Append) : Prop :=
  ∃ sending prev count, Continues rules arrived sending ∧
    step rules sending (.send append.sender append.recipient prev count) = some sent ∧
    sent.cluster.network.head? = some (.append append)

def AppendAcceptedSince (rules : Rules) (sent written : Run) (append : Append) : Prop :=
  ∃ receiving slot edit, Continues rules sent receiving ∧ receiving.cluster.network[slot]? = some (.append append) ∧
    (receiving.cluster.nodes append.recipient).online = true ∧
    ((receiving.cluster.nodes append.recipient).planReceive append).2 = some edit ∧
    step rules receiving (.append slot) = some written

def AppendCountedBy (rules : Rules) (written checked : Run) (append : Append) : Prop :=
  ∃ counting counted slot, Continues rules written counting ∧
    counting.cluster.network[slot]? = some (.acknowledged append) ∧
    step rules counting (.count slot) = some counted ∧ Continues rules counted checked

/-- The host pairs the counted reply with this send and acceptance.
Two sends can carry the same entries. Their tickets are distinct. -/
def FreshAppendTrace (rules : Rules) (arrived checked : Run)
    (leader voter : Peer) (term : UInt64) (append : Append) : Prop :=
  ∃ sent written, append.sender = leader ∧ append.recipient = voter ∧ append.term = term ∧
    AppendSentSince rules arrived sent append ∧ AppendAcceptedSince rules sent written append ∧
    AppendCountedBy rules written checked append

theorem FreshAppendTrace.extend {rules arrived checked later leader voter term append}
    (trace : FreshAppendTrace rules arrived checked leader voter term append)
    (more : Continues rules checked later) : FreshAppendTrace rules arrived later leader voter term append := by
  obtain ⟨sent, written, sender, recipient, sameTerm, send, accept, counting, counted, slot, afterWrite,
    queued, complete, rest⟩ := trace
  exact ⟨sent, written, sender, recipient, sameTerm, send, accept, counting, counted, slot, afterWrite,
    queued, complete, rest.trans more⟩

private theorem FreshAppendTrace.accepted_term {rules arrived checked leader voter term append}
    (trace : FreshAppendTrace rules arrived checked leader voter term append) :
    ∃ written, Continues rules arrived written ∧ (written.cluster.nodes voter).hard.term = term := by
  obtain ⟨sent, written, _, recipient, sameTerm, sentSince, acceptedSince, _⟩ := trace
  obtain ⟨sending, prev, count, afterInvocation, sentStep, _⟩ := sentSince
  obtain ⟨receiving, slot, _, afterSend, queued, online, accepted, delivered⟩ := acceptedSince
  have path := ((afterInvocation.next (.send append.sender append.recipient prev count) sentStep).trans afterSend).next
    (.append slot) delivered
  have received : step rules receiving (.append slot) = some { receiving with cluster := receiving.cluster.handleAppend append } := by
    simp [step, History.step, queued, online]
  cases Option.some.inj (delivered.symm.trans received)
  exact ⟨_, path, by simpa [Cluster.handleAppend, Cluster.update, recipient, sameTerm] using
    Node.receiveAppend_accepted_term accepted⟩

/-- A counted ticket keeps its trace as the reader waits for more replies. -/
theorem _root_.QuorumKit.Raft.History.AppendFlights.ContactsAfter.extend_changing
    {rules arrived checked later leader peer term stream fence sent}
    (contacts : AppendFlights.ContactsAfter stream fence sent
      (fun _ packet => FreshAppendTrace rules arrived checked leader peer term packet))
    (more : Continues rules checked later) : stream.ContactsAfter fence sent
      (fun _ packet => FreshAppendTrace rules arrived later leader peer term packet) := by
  refine ⟨contacts.pending, ?_⟩
  intro afterFence

  -- A score beyond the fence needs a real packet behind it. Follow its trace through the
  -- voter changes.
  obtain ⟨packet, trace⟩ := contacts.contact afterFence
  exact ⟨packet, trace.extend more⟩

/-- Count the reader and the peers with fresh successful append replies
under the voters on the reader's disk. The sampled commit index covers
every commit at invocation. A serving replica still has to apply it. -/
theorem Reached.fresh_read_floor {rules : Rules} {arrived checked : Run} (reached : Reached rules arrived)
    (leader : Peer) {campaign : Campaign} (active : (arrived.cluster.nodes leader).campaign = some campaign)
    (electedHere : elected (arrived.startingVoters leader) campaign = true)
    (ready : ∃ record ∈ arrived.cluster.commits, record.term = campaign.term)
    {fence : Nat} {sent : Peer → Nat → Append → Prop} (streams : Peer → AppendFlights)
    (contacts : ∀ peer, (streams peer).ContactsAfter fence (sent peer)
      (fun _ packet => FreshAppendTrace rules arrived checked leader peer campaign.term packet))
    (quorum : hasQuorum (rules.membership (arrived.cluster.nodes leader)).configuration
      (fun peer => decide (peer = leader ∨ fence < (streams peer).lastAck)) = true) :
    ∀ record ∈ arrived.cluster.commits, record.entries.length ≤ (arrived.cluster.nodes leader).committed := by
  apply reached.read_floor_without_higher_win leader active electedHere ready
  apply reached.read_contacts_exclude_higher_win leader active electedHere ready _ quorum
  intro voter heard
  rcases of_decide_eq_true heard with rfl | fresh
  · exact ⟨arrived, .here, (reached.ballots_at_term voter campaign active).symm⟩
  · obtain ⟨_, trace⟩ := (contacts voter).contact fresh
    exact trace.accepted_term

end QuorumKit.Raft.History.Changing
