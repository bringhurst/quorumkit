import QuorumKit.ElectionHistory.LogTransitions
import QuorumKit.ElectionHistory.StepFacts

/-!
# Where log entries come from

A leader puts a command at the next index in its log. A follower copies
that entry at the same index. An append request can arrive long after the
sender has stopped leading, so the proof follows the entry back to its
original write through the history. It does not look for the entry in
the sender's current log.

List offsets in this file start at zero. The first Raft log index is one.
A packet starts after its previous log index. That previous index is
also the list offset of the first entry in the packet.
-/

namespace QuorumKit.ElectionHistory

/-- The length of the leader's log before the write is the entry's offset.
Compare whole entries to link both the term and command to that write. -/
def Issued (proposals : List Proposal) (offset : Nat) (entry : Entry) : Prop :=
  ∃ write ∈ proposals, write.prior.length = offset ∧ write.entry = entry

/-- Every disk entry and every in-flight append entry names a write in the
same history at the same offset. A crash changes neither source. -/
private structure Traced (cluster : Cluster) : Prop where
  disk : ∀ peer offset entry, (cluster.nodes peer).entries[offset]? = some entry →
    Issued cluster.proposals offset entry
  network : ∀ append, Message.append append ∈ cluster.network →
    ∀ offset entry, append.request.entries[offset]? = some entry →
      Issued cluster.proposals (append.request.prevIndex + offset) entry

private theorem issued_cons {proposals offset entry} (write : Proposal) (known : Issued proposals offset entry) :
    Issued (write :: proposals) offset entry := by
  obtain ⟨original, member, index, command⟩ := known
  exact ⟨original, List.mem_cons_of_mem write member, index, command⟩

/-- Updating one replica leaves every other disk and the network alone. -/
private theorem traced_update {cluster peer node} (traced : Traced cluster)
    (writes : ∀ offset entry, node.entries[offset]? = some entry → Issued cluster.proposals offset entry) :
    Traced (cluster.update peer node) := by
  refine ⟨?_, traced.network⟩
  intro id offset entry present
  by_cases same : id = peer
  · exact writes offset entry (by simpa [Cluster.update, same] using present)
  · exact traced.disk id offset entry (by simpa [Cluster.update, same] using present)

private theorem traced_save {cluster voters peer node campaign} (traced : Traced cluster)
    (kept : node.entries = (cluster.nodes peer).entries) :
    Traced (cluster.saveCampaign voters peer node campaign) := by
  have updated := traced_update (node := { node with campaign := some campaign }) (peer := peer) traced
    (fun offset entry present => traced.disk peer offset entry (by simpa [kept] using present))
  exact ⟨updated.disk, updated.network⟩

private theorem traced_start {cluster voters peer hard campaign} (traced : Traced cluster) :
    Traced (cluster.start voters peer hard campaign) := by
  -- Changing the durable term does not touch the log. The new messages
  -- ask for votes. They contain log tips and no commands.
  let updated := cluster.update peer { cluster.nodes peer with hard, campaign := none }
  have saved : Traced updated := traced_update traced (traced.disk peer)
  have campaigning := traced_save (voters := voters) (campaign := campaign)
    (node := { cluster.nodes peer with hard }) (peer := peer) saved (by simp [updated, Cluster.update])
  refine ⟨campaigning.disk, ?_⟩
  intro append member
  rcases List.mem_append.mp member with new | old
  · obtain ⟨_, _, eq⟩ := List.mem_map.mp new
    cases eq
  · exact traced.network append old

private theorem traced_vote {cluster voter request} (traced : Traced cluster) :
    Traced (cluster.handleRequest voter request) := by
  let node := cluster.nodes voter
  let hard := (QuorumKit.step node.hard request).1
  let granted := (QuorumKit.step node.hard request).2
  let campaign := if hard.term = node.hard.term then node.campaign else none
  let updated := cluster.update voter { node with hard, campaign }
  have saved : Traced updated := traced_update traced (traced.disk voter)

  change Traced (if granted then updated.sendGrant ⟨voter, request.term, request.candidate⟩ else updated)
  split
  · exact ⟨saved.disk, fun append member => saved.network append (by simpa [Cluster.sendGrant] using member)⟩
  · exact saved

private theorem traced_propose {cluster peer voters command node} (traced : Traced cluster)
    (written : (cluster.nodes peer).propose voters command = some node) :
    Traced (cluster.recordProposal peer command node) := by
  unfold Cluster.recordProposal
  dsimp only
  obtain ⟨entries, _, _, _⟩ := Node.propose_writes_command written
  refine ⟨?_, fun append member offset entry present => issued_cons _ (traced.network append member offset entry present)⟩
  intro id offset entry present
  by_cases same : id = peer
  · subst id
    simp only [Cluster.update, ite_true, entries] at present
    rw [List.getElem?_append] at present
    split at present
    · exact issued_cons _ (traced.disk peer offset entry present)
    · rename_i added
      -- There is one new entry, at the offset just after the old log.
      have fits := (List.getElem?_eq_some_iff.mp present).choose
      simp only [List.length_singleton] at fits
      have index : offset = (cluster.nodes peer).entries.length := by omega
      simp [index] at present
      exact ⟨_, List.mem_cons_self, index.symm, present⟩
  · exact issued_cons _ (traced.disk id offset entry (by simpa [Cluster.update, same] using present))

private theorem traced_receive {cluster append} (traced : Traced cluster)
    (sent : Message.append append ∈ cluster.network) :
    Traced (cluster.update append.recipient ((cluster.nodes append.recipient).receiveAppend append)) := by
  apply traced_update traced
  intro offset entry present

  -- The merge either kept the command or took it from the packet. Use
  -- the source's offset to look up the original leader write.
  rcases Node.receiveAppend_entry_source present with kept | ⟨within, copied⟩
  · exact traced.disk append.recipient offset entry kept
  · have original := traced.network append sent (offset - append.request.prevIndex) entry copied
    simpa [Nat.add_sub_of_le within] using original

/-! ## Follow the command through arbitrary delivery and restart -/

private theorem traced_step {voters before after} (traced : Traced before)
    (taken : StepFacts voters before after) : Traced after := by
  cases taken with
  | start _ _ _ _ => exact traced_start traced
  | vote _ _ _ => exact traced_vote traced
  | grant _ _ _ _ _ => exact traced_save traced rfl
  | propose _ _ _ written => exact traced_propose traced written
  | send sender _ _ _ _ _ _ _ made =>
    -- A new packet keeps the entries it copied from the sender. Later
    -- changes to the sender's log cannot change the history of that copy.
    refine ⟨traced.disk, ?_⟩
    intro packet member offset entry present
    simp only [List.mem_cons, Message.append.injEq] at member
    rcases member with rfl | old
    · exact traced.disk sender _ entry (Node.makeAppend_entry_source made present)
    · exact traced.network packet old offset entry present
  | receive _ queued => exact traced_receive traced queued
  | drop slot =>
    exact ⟨traced.disk, fun append member => traced.network append ((List.eraseIdx_sublist _ _).subset member)⟩
  | crash peer | restart peer =>
    -- Crash and restart leave the log intact. No new proposal is needed.
    exact traced_update traced (traced.disk peer)
  | unchanged => exact traced

private theorem reached_traced {voters cluster} (reached : Reached voters cluster) : Traced cluster := by
  induction reached with
  | initial => exact ⟨by simp, by simp⟩
  | next _ _ taken ih => exact traced_step ih (step_facts taken)

/-- Any reachable disk entry has an earlier leader proposal for the same
term, command, and offset. This includes entries copied after a restart
and entries from packets delayed across terms. -/
theorem replica_entry_was_proposed {voters cluster} (reached : Reached voters cluster)
    (peer : Peer) (offset : Nat) (entry : Entry) (present : (cluster.nodes peer).entries[offset]? = some entry) :
    Issued cluster.proposals offset entry :=
  (reached_traced reached).disk peer offset entry present

/-- A queued append carries entries only from earlier leader proposals at
the corresponding offsets. Delivery does not need a fresh view of the
sender's log to use this fact. -/
theorem packet_entry_was_proposed {voters cluster} (reached : Reached voters cluster)
    (append : Append) (member : Message.append append ∈ cluster.network)
    (offset : Nat) (entry : Entry) (present : append.request.entries[offset]? = some entry) :
    Issued cluster.proposals (append.request.prevIndex + offset) entry :=
  (reached_traced reached).network append member offset entry present

end QuorumKit.ElectionHistory
