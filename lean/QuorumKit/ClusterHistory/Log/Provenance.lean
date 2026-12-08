import QuorumKit.ClusterHistory.Log.MergePrefix
import QuorumKit.ClusterHistory.Log.WriteIndexes

/-!
# The history of a log prefix

A leader writes a command after the prefix it has at that moment.
Followers receive copies. This proof links every entry and its prefix
back to the original write. For a packet in flight, use the log at send
time. The sender may have changed its log by delivery.

Raft compares just the term at the previous index. The comparison is
safe because a term and index identify one original write, including
its prefix. Use that fact before the append, then show the edit keeps
the prefix history true. List offsets start at zero in these proofs.
-/

namespace QuorumKit.ClusterHistory

/-- The leader's log length before the write is the entry's offset. -/
def Issued (proposals : List Proposal) (offset : Nat) (entry : Entry) : Prop :=
  ∃ write ∈ proposals, write.prior.length = offset ∧ write.entry = entry

/-- Seeing an entry also identifies the log through that entry. Keep the
whole prefix in the witness so matching terms can justify the next repair. -/
def PrefixOrigin (proposals : List Proposal) (entries : List Entry) (offset : Nat) (entry : Entry) : Prop :=
  ∃ write ∈ proposals, write.prior.length = offset ∧ write.entry = entry ∧
    write.prior ++ [write.entry] = entries.take (offset + 1)

private def Traces (proposals : List Proposal) (entries : List Entry) : Prop :=
  ∀ (offset : Nat) entry, entries[offset]? = some entry → PrefixOrigin proposals entries offset entry

private def BatchSource (append : Append) (entries : List Entry) : Prop :=
  termAt Entry.term (commandLog entries) append.request.prevIndex = some append.request.prevTerm ∧
    ∃ count, append.request.entries = (entries.drop append.request.prevIndex).take count

private theorem boundary_within {append : Append} {entries : List Entry}
    (boundary : termAt Entry.term (commandLog entries) append.request.prevIndex = some append.request.prevTerm) :
    append.request.prevIndex ≤ entries.length := by
  cases prev : append.request.prevIndex with
  | zero => simp
  | succ offset =>
    simp [prev, termAt, commandLog, Option.map_eq_some_iff] at boundary
    obtain ⟨_, atIndex, _⟩ := boundary
    exact Nat.succ_le_of_lt (List.getElem?_eq_some_iff.mp atIndex).choose

private structure Traced (cluster : Cluster) : Prop where
  disk : ∀ peer, Traces cluster.proposals (cluster.nodes peer).entries
  network : ∀ append, Message.append append ∈ cluster.network →
    ∃ entries, Traces cluster.proposals entries ∧ BatchSource append entries

private theorem traces_cons {proposals entries} (added : Proposal) (known : Traces proposals entries) :
    Traces (added :: proposals) entries := by
  intro offset entry present
  obtain ⟨write, member, index, command, logPrefix⟩ := known offset entry present
  exact ⟨write, List.mem_cons_of_mem added member, index, command, logPrefix⟩

/-- Taking a prefix preserves the proof for every entry it includes. -/
private theorem traces_of_prefix {proposals entries shorter} (known : Traces proposals entries)
    (initial : shorter <+: entries) : Traces proposals shorter := by
  obtain ⟨suffix, rfl⟩ := initial
  intro offset entry present
  obtain ⟨fits, _⟩ := List.getElem?_eq_some_iff.mp present
  have original : (shorter ++ suffix)[offset]? = some entry := by
    rw [List.getElem?_append_left fits]
    exact present
  obtain ⟨write, member, index, command, logPrefix⟩ := known offset entry original
  rw [List.take_append_of_le_length (by omega : offset + 1 ≤ shorter.length)] at logPrefix
  exact ⟨write, member, index, command, logPrefix⟩

/-- When terms match, both entries came from the same write. That write
records one command and one prefix. This applies to a disk log and a copy
in flight as well as to two disks. -/
theorem StorageReached.same_term_same_origin {voters cluster} (reached : StorageReached voters cluster) {a b : List Entry}
    {offset : Nat} {x y : Entry} (first : PrefixOrigin cluster.proposals a offset x)
    (second : PrefixOrigin cluster.proposals b offset y) (term : x.term = y.term) :
    x = y ∧ a.take (offset + 1) = b.take (offset + 1) := by
  obtain ⟨p, memberP, indexP, entryP, logP⟩ := first
  obtain ⟨q, memberQ, indexQ, entryQ, logQ⟩ := second
  have same := reached.proposals_same_term_index p q memberP memberQ
    (congrArg Entry.term entryP |>.trans (term.trans (congrArg Entry.term entryQ).symm))
    (indexP.trans indexQ.symm)
  subst q
  exact ⟨entryP.symm.trans entryQ, logP.symm.trans logQ⟩

theorem same_term_same_origin {voters cluster} (reached : Reached voters cluster) {a b : List Entry}
    {offset : Nat} {x y : Entry} (first : PrefixOrigin cluster.proposals a offset x)
    (second : PrefixOrigin cluster.proposals b offset y) (term : x.term = y.term) :
    x = y ∧ a.take (offset + 1) = b.take (offset + 1) :=
  reached.with_storage.same_term_same_origin first second term

private theorem same_term_same_prefix {voters cluster} (reached : StorageReached voters cluster)
    {a b : List Entry} (first : Traces cluster.proposals a) (second : Traces cluster.proposals b)
    {offset : Nat} {x y : Entry} (xa : a[offset]? = some x) (yb : b[offset]? = some y) (term : x.term = y.term) :
    x = y ∧ a.take (offset + 1) = b.take (offset + 1) :=
  reached.same_term_same_origin (first offset x xa) (second offset y yb) term

/-- Index zero has no command before the batch. For a positive index,
look up the element one position earlier in the list and compare its term. -/
private theorem matched_previous_prefix {voters cluster} (reached : StorageReached voters cluster)
    {a b : List Entry} (first : Traces cluster.proposals a) (second : Traces cluster.proposals b)
    (prev : Nat) (term : UInt64)
    (xa : termAt Entry.term (commandLog a) prev = some term)
    (yb : termAt Entry.term (commandLog b) prev = some term) : a.take prev = b.take prev := by
  cases prev with
  | zero => rfl
  | succ offset =>
    simp [termAt, commandLog, Option.map_eq_some_iff] at xa yb
    obtain ⟨x, xAt, xTerm⟩ := xa
    obtain ⟨y, yAt, yTerm⟩ := yb
    exact (same_term_same_prefix reached first second xAt yAt (xTerm.trans yTerm.symm)).2

private theorem traced_update {cluster peer node} (traced : Traced cluster)
    (writes : Traces cluster.proposals node.entries) : Traced (cluster.update peer node) := by
  refine ⟨?_, traced.network⟩
  intro id
  by_cases same : id = peer
  · simpa [Cluster.update, same] using writes
  · simpa [Cluster.update, same] using traced.disk id

private theorem traced_save {cluster voters peer node campaign} (traced : Traced cluster)
    (kept : node.entries = (cluster.nodes peer).entries) :
    Traced (cluster.saveCampaign voters peer node campaign) := by
  have updated := traced_update (node := { node with campaign := some campaign }) (peer := peer) traced
    (by simpa [kept] using traced.disk peer)
  exact ⟨updated.disk, updated.network⟩

private theorem traced_start {cluster voters peer hard campaign} (traced : Traced cluster) :
    Traced (cluster.start voters peer hard campaign) := by
  -- Starting a campaign changes the term and sends vote requests. The
  -- old command log and all queued append copies stay as they were.
  let updated := cluster.update peer { cluster.nodes peer with hard, campaign := none }
  have saved : Traced updated := traced_update traced (traced.disk peer)
  have campaigning := traced_save (voters := voters) (campaign := campaign)
    (node := { cluster.nodes peer with hard, matchIndex := fun _ => 0 }) (peer := peer) saved (by simp [updated, Cluster.update])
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
  let matchIndex := if campaign.isSome then node.matchIndex else fun _ => 0
  let updated := cluster.update voter { node with hard, campaign, matchIndex }
  have saved : Traced updated := traced_update traced (traced.disk voter)

  change Traced (if granted then updated.sendGrant ⟨voter, request.term, request.candidate⟩ else updated)
  split
  · exact ⟨saved.disk, fun append member => saved.network append (by simpa [Cluster.sendGrant] using member)⟩
  · exact saved

private theorem traced_propose {cluster peer voters command node} (traced : Traced cluster)
    (written : (cluster.nodes peer).propose voters command = some node) :
    Traced (cluster.recordProposal peer command node) := by
  -- The new write records the old tip and the command following it.
  -- Every earlier entry still has the same prefix as before.
  unfold Cluster.recordProposal
  dsimp only
  obtain ⟨entries, _, _, _⟩ := Node.propose_writes_command written
  refine ⟨?_, ?_⟩
  · intro id
    by_cases same : id = peer
    · subst id
      simp only [Cluster.update, ite_true, entries]
      intro offset entry present
      have fits := (List.getElem?_eq_some_iff.mp present).choose
      rw [List.getElem?_append] at present
      split at present
      · rename_i original
        unfold PrefixOrigin
        rw [List.take_append_of_le_length (Nat.succ_le_of_lt original)]
        exact traces_cons _ (traced.disk peer) offset entry present
      · rename_i added
        have index : offset = (cluster.nodes peer).entries.length := by
          simp at fits
          omega
        have command : (⟨(cluster.nodes peer).hard.term, command⟩ : Entry) = entry := by
          simpa [index] using present
        refine ⟨_, List.mem_cons_self, index.symm, command, ?_⟩
        rw [index, List.take_of_length_le (by simp)]
    · simpa [Cluster.update, same] using traces_cons _ (traced.disk id)
  · intro append member
    obtain ⟨sender, source, batch⟩ := traced.network append member
    exact ⟨sender, traces_cons _ source, batch⟩

private structure AcceptedBatch (old written sender : List Entry) (through : Nat) : Prop where
  origin : written = old ∨ written <+: sender
  covered : sender.take through <+: written
  keeps : ∀ common : List Entry, common <+: old → (common <+: sender ∨ sender <+: common) → common <+: written

private theorem accepted_prefix {voters cluster append edit sender} (reached : StorageReached voters cluster)
    (receiverTrace : Traces cluster.proposals (cluster.nodes append.recipient).entries)
    (senderTrace : Traces cluster.proposals sender) (source : BatchSource append sender)
    (planned : ((cluster.nodes append.recipient).planReceive append).2 = some edit) :
    let node := cluster.nodes append.recipient
    let written := (node.receiveAppend append).entries
    AcceptedBatch node.entries written sender append.through := by
  let node := cluster.nodes append.recipient
  obtain ⟨senderPrev, count, batch⟩ := source
  have merged := Node.receiveAppend_merges_entries planned
  simp only [appendLog] at merged
  split at merged
  · rename_i receiverPrev
    -- The matched term certifies the prefix before the batch. Term
    -- matches inside the batch certify each command the merge skips.
    have common := matched_previous_prefix reached receiverTrace senderTrace
      append.request.prevIndex append.request.prevTerm receiverPrev senderPrev
    have shared : TermsIdentify Entry.term node.entries sender :=
      fun _ _ _ xa yb term => (same_term_same_prefix reached receiverTrace senderTrace xa yb term).1
    simp only [Option.map_eq_some_iff] at merged
    obtain ⟨entries, edited, result⟩ := merged
    change mergeAfter Entry.term append.request.prevIndex node.committed node.entries append.request.entries = some entries at edited
    rw [batch] at edited
    have same : entries = (node.receiveAppend append).entries := congrArg LogView.entries result
    obtain ⟨origin, covered⟩ := mergeAfter_from_one Entry.term _ _ count node.entries sender entries common shared edited
    refine ⟨same ▸ origin, ?_, ?_⟩
    · change sender.take append.through <+: (node.receiveAppend append).entries
      rw [← same]
      simpa [Append.through, batch] using covered
    · intro initial localHas senderHas
      rw [← same]
      exact mergeAfter_keeps_shared_prefix Entry.term _ _ _ (boundary_within senderPrev) common shared
        localHas senderHas edited
  · contradiction

private theorem trace_full_edit {voters cluster append} (reached : StorageReached voters cluster)
    (traced : Traced cluster) (sent : Message.append append ∈ cluster.network) :
    Traces cluster.proposals ((cluster.nodes append.recipient).receiveAppend append).entries := by
  cases planned : ((cluster.nodes append.recipient).planReceive append).2 with
  | none => simpa [Node.receiveAppend, planned] using traced.disk append.recipient
  | some edit =>
    obtain ⟨_, senderTrace, source⟩ := traced.network append sent
    obtain ⟨origin, _, _⟩ := accepted_prefix reached (traced.disk _) senderTrace source planned
    rcases origin with kept | copied
    · rw [kept]
      exact traced.disk append.recipient
    · exact traces_of_prefix senderTrace copied

private theorem traced_receive {voters cluster append} (reached : StorageReached voters cluster) (traced : Traced cluster)
    (sent : Message.append append ∈ cluster.network) : Traced (cluster.handleAppend append) := by
  have updated := traced_update (peer := append.recipient) traced (trace_full_edit reached traced sent)
  refine ⟨updated.disk, ?_⟩
  intro packet member
  apply traced.network packet
  unfold Cluster.handleAppend at member
  dsimp only at member
  split at member <;> simpa using member

private theorem traced_step {voters before after} (reached : StorageReached voters before) (traced : Traced before)
    (taken : StepFacts voters before after) : Traced after := by
  cases taken with
  | start _ _ _ _ => exact traced_start traced
  | vote _ _ _ => exact traced_vote traced
  | grant _ _ _ _ _ => exact traced_save traced rfl
  | propose _ _ _ written => exact traced_propose traced written
  | send sender recipient prev count _ _ _ _ made =>
    -- Use the sender log at the time it made the packet. The sender
    -- might change that log before the packet arrives.
    refine ⟨traced.disk, ?_⟩
    intro packet member
    simp only [List.mem_cons, Message.append.injEq] at member
    rcases member with rfl | old
    · obtain ⟨_, _, _, boundary, batch⟩ := Node.makeAppend_source made
      exact ⟨_, traced.disk sender, boundary, count, batch⟩
    · exact traced.network packet old
  | receive _ queued => exact traced_receive reached traced queued
  | drop slot =>
    exact ⟨traced.disk, fun append member => traced.network append ((List.eraseIdx_sublist _ _).subset member)⟩
  | matchReply append _ _ => exact traced_update traced (traced.disk append.sender)
  | commit peer index _ _ =>
    have updated := traced_update (peer := peer) (node := { before.nodes peer with committed := index }) traced (traced.disk peer)
    exact ⟨updated.disk, updated.network⟩
  | crash peer | restart peer =>
    -- A restart does not invent a new copy or a new command history.
    exact traced_update traced (traced.disk peer)
  | unchanged => exact traced

private theorem traced_failed_append {voters cluster after slot disk} (reached : StorageReached voters cluster)
    (traced : Traced cluster) (taken : failAppend cluster slot disk = some after) : Traced after := by
  obtain ⟨append, stopped, queued, _, failed, rfl⟩ := failAppend_result taken
  apply traced_update traced
  cases disk with
  | unchanged =>
    simp [Node.afterFailedAppend] at failed
    exact failed.2 ▸ traced.disk append.recipient
  | termAndVote =>
    simp [Node.afterFailedAppend] at failed
    exact failed.2 ▸ traced.disk append.recipient
  | cut kept => exact traces_of_prefix (traced.disk append.recipient) (failed_cut_prefix failed)
  | suffix written =>
    -- Trace the surviving entries against the planned edit. There is no
    -- acknowledgment in this step.
    have sent := List.mem_of_getElem? queued
    exact traces_of_prefix (trace_full_edit reached traced sent) (failed_suffix_prefix failed)

private theorem reached_traced {voters cluster} (reached : StorageReached voters cluster) : Traced cluster := by
  induction reached with
  | initial => exact ⟨by simp [Traces], by simp⟩
  | next prior _ taken ih => exact traced_step prior ih (step_facts taken)
  | appendFailure prior _ _ taken ih => exact traced_failed_append prior ih taken

private theorem source_covers_index {append entries} (source : BatchSource append entries) :
    append.through ≤ entries.length := by
  obtain ⟨boundary, _, batch⟩ := source
  have fits := boundary_within boundary
  simp [Append.through, batch, List.length_take]
  omega

/-- The receiver writes the prefix identified by a matching boundary and
batch. This formulation lets a caller name the sender's log from an
actual send event, as long as it is still part of the sender's disk log. -/
theorem StorageReached.accepted_append_matches_source {voters cluster append edit entries}
    (reached : StorageReached voters cluster)
    (sentPrefix : entries <+: (cluster.nodes append.sender).entries)
    (boundary : termAt Entry.term (commandLog entries) append.request.prevIndex = some append.request.prevTerm)
    (batch : ∃ count, append.request.entries = (entries.drop append.request.prevIndex).take count)
    (planned : ((cluster.nodes append.recipient).planReceive append).2 = some edit) :
    append.through ≤ entries.length ∧
      entries.take append.through = ((cluster.handleAppend append).nodes append.recipient).entries.take append.through := by
  have traced := reached_traced reached
  have source : BatchSource append entries := ⟨boundary, batch⟩
  have through := source_covers_index source
  have covered := (accepted_prefix reached (traced.disk _) (traces_of_prefix (traced.disk _) sentPrefix)
    source planned).covered
  have exactPrefix := List.prefix_iff_eq_take.mp covered
  rw [List.length_take_of_le through] at exactPrefix
  exact ⟨through, by simpa [Cluster.handleAppend, Cluster.update] using exactPrefix⟩

theorem accepted_append_matches_source {voters cluster append edit entries} (reached : Reached voters cluster)
    (sentPrefix : entries <+: (cluster.nodes append.sender).entries)
    (boundary : termAt Entry.term (commandLog entries) append.request.prevIndex = some append.request.prevTerm)
    (batch : ∃ count, append.request.entries = (entries.drop append.request.prevIndex).take count)
    (planned : ((cluster.nodes append.recipient).planReceive append).2 = some edit) :
    append.through ≤ entries.length ∧
      entries.take append.through = ((cluster.handleAppend append).nodes append.recipient).entries.take append.through :=
  reached.with_storage.accepted_append_matches_source sentPrefix boundary batch planned

/-- A successful reply covers the exact prefix in the sender's log at
send time. A heartbeat covers the prefix through its previous index.
This theorem describes the receiver at the step that writes the edit.
A reply may arrive at the leader after the receiver has changed again. -/
theorem accepted_append_covers_prefix {voters cluster append edit} (reached : Reached voters cluster)
    (sent : Message.append append ∈ cluster.network)
    (planned : ((cluster.nodes append.recipient).planReceive append).2 = some edit) :
    ∃ source : List Entry, append.through ≤ source.length ∧
      termAt Entry.term (commandLog source) append.request.prevIndex = some append.request.prevTerm ∧
      source.take append.through = ((cluster.handleAppend append).nodes append.recipient).entries.take append.through ∧
      (source.drop append.request.prevIndex).take append.request.entries.length = append.request.entries := by
  have traced := reached_traced reached.with_storage
  obtain ⟨entries, senderTrace, source⟩ := traced.network append sent
  have covered := (accepted_prefix reached.with_storage (traced.disk _) senderTrace source planned).covered
  have through := source_covers_index source
  obtain ⟨boundary, count, batch⟩ := source
  refine ⟨entries, through, boundary, ?_, ?_⟩
  · have exactlyCovered := List.prefix_iff_eq_take.mp covered
    rw [List.length_take_of_le through] at exactlyCovered
    simpa [Cluster.handleAppend, Cluster.update] using exactlyCovered
  · rw [batch, List.length_take, ← List.take_take, List.take_length]

private theorem accepted_batch_from_send {voters atSend before append prev count edit}
    (reached : StorageReached voters atSend) (later : StorageContinues voters atSend before)
    (made : (atSend.nodes append.sender).makeAppend append.sender append.recipient prev count = some append)
    (planned : ((before.nodes append.recipient).planReceive append).2 = some edit) :
    AcceptedBatch (before.nodes append.recipient).entries ((before.nodes append.recipient).receiveAppend append).entries
      (atSend.nodes append.sender).entries append.through := by
  have now := later.reached reached
  obtain ⟨_, _, _, boundary, batch⟩ := Node.makeAppend_source made
  have senderTrace : Traces before.proposals (atSend.nodes append.sender).entries := by
    intro offset entry present
    obtain ⟨write, member, index, command, path⟩ :=
      (reached_traced reached).disk append.sender offset entry present
    exact ⟨write, later.proposal_stays_in_history member, index, command, path⟩
  exact accepted_prefix now ((reached_traced now).disk append.recipient) senderTrace
    ⟨boundary, count, batch⟩ planned

/-- The receiver now has the prefix through the last index in a batch
from this send. The sender's disk may have changed since the send. -/
theorem StorageReached.accepted_append_matches_sent_log {voters atSend before append prev count edit}
    (reached : StorageReached voters atSend) (later : StorageContinues voters atSend before)
    (made : (atSend.nodes append.sender).makeAppend append.sender append.recipient prev count = some append)
    (planned : ((before.nodes append.recipient).planReceive append).2 = some edit) :
    (atSend.nodes append.sender).entries.take append.through <+:
      ((before.nodes append.recipient).receiveAppend append).entries :=
  (accepted_batch_from_send reached later made planned).covered

/-- A failed append leaves a prefix of the old receiver log or of the
log that supplied the batch. The send's log is the one from that step,
even if the sender now has a different suffix. -/
theorem StorageReached.failed_append_uses_sent_or_local_log {voters atSend before append prev count stopped disk}
    (reached : StorageReached voters atSend) (later : StorageContinues voters atSend before)
    (made : (atSend.nodes append.sender).makeAppend append.sender append.recipient prev count = some append)
    (failed : (before.nodes append.recipient).afterFailedAppend append disk = some stopped) :
    stopped.entries <+: (before.nodes append.recipient).entries ∨
      stopped.entries <+: (atSend.nodes append.sender).entries := by
  cases disk with
  | unchanged =>
    simp [Node.afterFailedAppend] at failed
    exact Or.inl (failed.2 ▸ List.prefix_rfl)
  | termAndVote =>
    simp [Node.afterFailedAppend] at failed
    exact Or.inl (failed.2 ▸ List.prefix_rfl)
  | cut _ => exact Or.inl (failed_cut_prefix failed)
  | suffix _ =>
    obtain ⟨_, planned, _⟩ := failed_suffix failed
    have saved := failed_suffix_prefix failed
    rcases (accepted_batch_from_send reached later made planned).origin with same | copied
    · exact Or.inl (same ▸ saved)
    · exact Or.inr (saved.trans copied)

theorem accepted_append_matches_sent_log {voters atSend before append prev count edit}
    (reached : Reached voters atSend) (later : Continues voters atSend before)
    (made : (atSend.nodes append.sender).makeAppend append.sender append.recipient prev count = some append)
    (planned : ((before.nodes append.recipient).planReceive append).2 = some edit) :
    (atSend.nodes append.sender).entries.take append.through <+:
      ((before.nodes append.recipient).receiveAppend append).entries :=
  reached.with_storage.accepted_append_matches_sent_log later.with_storage made planned

/-- An append from a compatible log leaves the common prefix in place.
Use the sender log at the original send even if its disk now differs.
The receiver needs no commit index to preserve this prefix. -/
theorem StorageReached.append_keeps_comparable_prefix {voters atSend before append prev count}
    (reached : StorageReached voters atSend) (later : StorageContinues voters atSend before)
    (made : (atSend.nodes append.sender).makeAppend append.sender append.recipient prev count = some append)
    {common : List Entry} (localHas : common <+: (before.nodes append.recipient).entries)
    (compatible : common <+: (atSend.nodes append.sender).entries ∨ (atSend.nodes append.sender).entries <+: common) :
    common <+: ((before.handleAppend append).nodes append.recipient).entries := by
  cases planned : ((before.nodes append.recipient).planReceive append).2 with
  | none => simpa [Cluster.handleAppend, Cluster.update, Node.receiveAppend, planned] using localHas
  | some edit =>
    have merged := accepted_batch_from_send reached later made planned
    simpa [Cluster.handleAppend, Cluster.update] using merged.keeps common localHas compatible

theorem append_keeps_comparable_prefix {voters atSend before append prev count}
    (reached : Reached voters atSend) (later : Continues voters atSend before)
    (made : (atSend.nodes append.sender).makeAppend append.sender append.recipient prev count = some append)
    {common : List Entry} (localHas : common <+: (before.nodes append.recipient).entries)
    (compatible : common <+: (atSend.nodes append.sender).entries ∨ (atSend.nodes append.sender).entries <+: common) :
    common <+: ((before.handleAppend append).nodes append.recipient).entries :=
  reached.with_storage.append_keeps_comparable_prefix later.with_storage made localHas compatible

/-- A disk entry and the prefix through it match an earlier proposal. -/
theorem StorageReached.replica_prefix_was_proposed {voters cluster} (reached : StorageReached voters cluster)
    (peer : Peer) (offset : Nat) (entry : Entry) (present : (cluster.nodes peer).entries[offset]? = some entry) :
    PrefixOrigin cluster.proposals (cluster.nodes peer).entries offset entry :=
  (reached_traced reached).disk peer offset entry present

/-- The term, command, and offset on disk come from one proposal. -/
theorem StorageReached.replica_entry_was_proposed {voters cluster} (reached : StorageReached voters cluster)
    (peer : Peer) (offset : Nat) (entry : Entry) (present : (cluster.nodes peer).entries[offset]? = some entry) :
    Issued cluster.proposals offset entry := by
  obtain ⟨write, member, index, command, _⟩ := reached.replica_prefix_was_proposed peer offset entry present
  exact ⟨write, member, index, command⟩

/-- The copy in the network has the same command and index as the leader's
original proposal. -/
theorem StorageReached.packet_entry_was_proposed {voters cluster} (reached : StorageReached voters cluster)
    (append : Append) (member : Message.append append ∈ cluster.network)
    (offset : Nat) (entry : Entry) (present : append.request.entries[offset]? = some entry) :
    Issued cluster.proposals (append.request.prevIndex + offset) entry := by
  obtain ⟨sender, source, _, count, batch⟩ := (reached_traced reached).network append member
  rw [batch] at present
  simp [List.getElem?_take, List.getElem?_drop] at present
  obtain ⟨write, member, index, command, _⟩ := source _ entry present.2
  exact ⟨write, member, index, command⟩

theorem replica_prefix_was_proposed {voters cluster} (reached : Reached voters cluster)
    (peer : Peer) (offset : Nat) (entry : Entry) (present : (cluster.nodes peer).entries[offset]? = some entry) :
    PrefixOrigin cluster.proposals (cluster.nodes peer).entries offset entry :=
  reached.with_storage.replica_prefix_was_proposed peer offset entry present

theorem replica_entry_was_proposed {voters cluster} (reached : Reached voters cluster)
    (peer : Peer) (offset : Nat) (entry : Entry) (present : (cluster.nodes peer).entries[offset]? = some entry) :
    Issued cluster.proposals offset entry :=
  reached.with_storage.replica_entry_was_proposed peer offset entry present

theorem packet_entry_was_proposed {voters cluster} (reached : Reached voters cluster)
    (append : Append) (member : Message.append append ∈ cluster.network)
    (offset : Nat) (entry : Entry) (present : append.request.entries[offset]? = some entry) :
    Issued cluster.proposals (append.request.prevIndex + offset) entry :=
  reached.with_storage.packet_entry_was_proposed append member offset entry present

end QuorumKit.ClusterHistory
