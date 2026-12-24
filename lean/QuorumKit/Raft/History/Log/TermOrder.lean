import QuorumKit.Raft.History.Log.Tips

/-!
# Terms along a replica's log

A leader adds its own term at the end of the log. An append copies a
slice of that log after a matching term. Both rules keep older terms
before newer ones. Following them through the cluster history lets an
election proof use the last term as the greatest term on disk.
-/

namespace QuorumKit.Raft.History

/-- Include the empty boundary at index zero. No command can come from
beyond the durable term of the replica that stores it. -/
structure OrderedTerms (term : UInt64) (entries : List Entry) : Prop where
  ordered : (0 :: entries.map Entry.term).Pairwise (· ≤ ·)
  past : ∀ entry ∈ entries, entry.term ≤ term

theorem OrderedTerms.term_le_of_before {term entries} (terms : OrderedTerms term entries)
    {i j : Nat} {first last : Entry} (earlier : i < j) (a : entries[i]? = some first) (b : entries[j]? = some last) :
    first.term ≤ last.term := by
  obtain ⟨iFits, firstAt⟩ := List.getElem?_eq_some_iff.mp a
  obtain ⟨jFits, lastAt⟩ := List.getElem?_eq_some_iff.mp b
  have ordered := (List.pairwise_cons.mp terms.ordered).2
  have le := List.Pairwise.rel_getElem_of_lt (by simpa only [List.length_map] using iFits)
    (by simpa only [List.length_map] using jFits) ordered earlier
  simpa only [List.getElem_map, firstAt, lastAt] using le

theorem OrderedTerms.raise {old next entries} (terms : OrderedTerms old entries) (later : old ≤ next) :
    OrderedTerms next entries :=
  ⟨terms.ordered, fun entry member => UInt64.le_trans (terms.past entry member) later⟩

/-- Losing the tail does not change the order or add newer terms. -/
theorem OrderedTerms.of_prefix {term shorter longer} (terms : OrderedTerms term longer) (kept : shorter <+: longer) :
    OrderedTerms term shorter :=
  ⟨terms.ordered.sublist (.cons_cons _ (kept.map Entry.term).sublist),
    fun entry member => terms.past entry (kept.subset member)⟩

/-- A new record in the local term follows every earlier record. -/
theorem OrderedTerms.snoc {term entries} (terms : OrderedTerms term entries) (command : Nat) :
    OrderedTerms term (entries ++ [⟨term, command⟩]) := by
  refine ⟨?_, ?_⟩
  · simp only [List.map_append, List.map_cons, List.map_nil, ← List.cons_append]
    refine List.pairwise_append.mpr ⟨terms.ordered, by simp, ?_⟩
    intro older member newest atEnd
    have same : newest = term := by simpa using atEnd
    subst newest
    rcases List.mem_cons.mp member with rfl | fromLog
    · exact UInt64.zero_le
    · obtain ⟨entry, stored, rfl⟩ := List.mem_map.mp fromLog
      exact terms.past entry stored
  · intro entry member
    rcases List.mem_append.mp member with older | new
    · exact terms.past entry older
    · have same : entry = ⟨term, command⟩ := by simpa using new
      subst entry
      exact UInt64.le_refl _

private theorem propose_terms {node next : Node} {voters command}
    (terms : OrderedTerms node.hard.term node.entries) (written : node.propose voters command = some next) :
    OrderedTerms next.hard.term next.entries := by
  -- Appending one command adds the leader's current term at the end. Every entry already on
  -- disk has a term at most that large.
  obtain ⟨entries, term, _, _⟩ := Node.propose_writes_command written
  rw [entries, term]
  exact terms.snoc command

/-- The request's previous term and its batch form one ordered slice.
The terms and the upper limit come from the sender at send time. -/
private structure BatchTerms (append : Append) : Prop where
  ordered : (append.request.prevTerm :: append.request.entries.map Entry.term).Pairwise (· ≤ ·)
  past : ∀ entry ∈ append.request.entries, entry.term ≤ append.term

private theorem send_terms {node : Node} {sender recipient prev count append}
    (terms : OrderedTerms node.hard.term node.entries)
    (sent : node.makeAppend sender recipient prev count = some append) : BatchTerms append := by
  obtain ⟨_, _, term, boundary, batch⟩ := Node.makeAppend_source sent
  let logTerms := 0 :: node.entries.map Entry.term
  have atBoundary : logTerms[append.request.prevIndex]? = some append.request.prevTerm := by
    generalize append.request.prevIndex = index at boundary ⊢
    cases index with
    | zero => simpa [logTerms, termAt, Node.log, commandLog] using boundary
    | succ offset => simpa [logTerms, termAt, Node.log, commandLog, List.getElem?_map] using boundary
  obtain ⟨within, equal⟩ := List.getElem?_eq_some_iff.mp atBoundary
  have slice : List.Pairwise (· ≤ ·) ((logTerms.drop append.request.prevIndex).take (count + 1)) :=
    terms.ordered.drop.take
  rw [List.drop_eq_getElem_cons within, equal] at slice

  refine ⟨?_, ?_⟩
  · simpa [batch, logTerms, ← List.map_drop, ← List.map_take] using slice
  · intro entry member
    rw [term]
    exact terms.past entry (List.mem_of_mem_drop (List.mem_of_mem_take (batch ▸ member)))

private theorem receive_terms {node : Node} {append : Append}
    (terms : OrderedTerms node.hard.term node.entries) (incoming : BatchTerms append) :
    OrderedTerms (node.receiveAppend append).hard.term (node.receiveAppend append).entries := by
  cases planned : (node.planReceive append).2 with
  | none =>
    have unchanged : (node.receiveAppend append).entries = node.entries := by simp [Node.receiveAppend, planned]
    rw [unchanged]
    exact terms.raise (node.receiveAppend_preserves_vote append).1
  | some edit =>
    have merged := Node.receiveAppend_merges_entries planned
    have ordered := appendLog_preserves_term_order Entry.term node.log _ append.request
      terms.ordered incoming.ordered merged
    refine ⟨ordered, ?_⟩
    rw [Node.receiveAppend_accepted_term planned]
    intro entry member
    obtain ⟨index, present⟩ := List.mem_iff_getElem?.mp member
    rcases Node.receiveAppend_entry_source present with older | ⟨_, received⟩
    · have current := stepAppend_accepts_current_term _ _ _ _ edit planned
      exact UInt64.le_trans (terms.past entry (List.mem_of_getElem? older)) current
    · exact incoming.past entry (List.mem_of_getElem? received)

private theorem failed_append_terms {node stopped : Node} {append : Append} {disk : AppendDisk}
    (terms : OrderedTerms node.hard.term node.entries) (incoming : BatchTerms append)
    (failed : node.afterFailedAppend append disk = some stopped) : OrderedTerms stopped.hard.term stopped.entries := by
  have raised := (failed_append_preserves_vote failed).1
  cases disk with
  | unchanged =>
    simp [Node.afterFailedAppend] at failed
    exact failed.2 ▸ terms
  | termAndVote =>
    simp [Node.afterFailedAppend] at failed
    rw [← failed.2] at raised ⊢
    exact terms.raise raised
  | cut kept =>
    exact (terms.raise raised).of_prefix (failed_cut_prefix failed)
  | suffix written =>
    have kept := failed_suffix_prefix failed
    obtain ⟨_, _, rfl⟩ := failed_suffix failed
    exact (receive_terms terms incoming).of_prefix kept

structure Terms (cluster : Cluster) : Prop where
  disks : ∀ peer, OrderedTerms (cluster.nodes peer).hard.term (cluster.nodes peer).entries
  queued : ∀ append, Message.append append ∈ cluster.network → BatchTerms append

theorem Terms.update {cluster peer node} (terms : Terms cluster)
    (changed : OrderedTerms node.hard.term node.entries) : Terms (cluster.update peer node) := by
  refine ⟨?_, terms.queued⟩
  intro id
  by_cases same : id = peer
  · simpa [Cluster.update, same] using changed
  · simpa [Cluster.update, same] using terms.disks id

theorem Terms.sent {cluster sender recipient prev count append} (terms : Terms cluster)
    (made : (cluster.nodes sender).makeAppend sender recipient prev count = some append) :
    Terms { cluster with network := .append append :: cluster.network } := by
  refine ⟨terms.disks, ?_⟩
  intro packet queued
  rcases List.mem_cons.mp queued with equal | old
  · cases Message.append.inj equal
    exact send_terms (terms.disks sender) made
  · exact terms.queued packet old

theorem Terms.step {voters before after} (terms : Terms before) (taken : StepFacts voters before after) :
    Terms after := by
  cases taken with
  | start peer hard campaign started =>
    have raised := (startElection_raises_term _ _ _ _ _ _ started).1
    have updated := terms.update (peer := peer) (node := { before.nodes peer with
      hard, campaign := some campaign, matchIndex := fun _ => 0 })
      ((terms.disks peer).raise (UInt64.le_of_lt raised))
    refine ⟨?_, ?_⟩
    · intro id
      by_cases same : id = peer <;>
        simpa [Cluster.start, Cluster.saveCampaign, Cluster.update, same] using updated.disks id
    · intro append queued
      rcases List.mem_append.mp queued with new | old
      · obtain ⟨_, _, eq⟩ := List.mem_map.mp new
        cases eq
      · exact terms.queued append old
  | vote peer request _ =>
    let node := before.nodes peer
    let hard := (QuorumKit.Raft.step node.hard request).1
    let campaign := if hard.term = node.hard.term then node.campaign else none
    let matchIndex := if campaign.isSome then node.matchIndex else fun _ => 0
    let saved := before.update peer { node with hard, campaign, matchIndex }
    have updated : Terms saved := terms.update ((terms.disks peer).raise (step_term_monotone _ _))
    change Terms (if (QuorumKit.Raft.step node.hard request).2 then
      saved.sendGrant ⟨peer, request.term, request.candidate⟩ else saved)
    split
    · exact ⟨updated.disks, fun append queued => updated.queued append (by simpa [Cluster.sendGrant] using queued)⟩
    · exact updated
  | grant grant campaign _ _ _ =>
    let c := recordGrant (.stable voters) campaign ⟨grant.voter, grant.term, grant.term, true⟩
    have updated := terms.update (peer := grant.candidate)
      (node := { before.nodes grant.candidate with campaign := some c }) (terms.disks grant.candidate)
    exact ⟨updated.disks, updated.queued⟩
  | propose peer _ _ written =>
    have updated := terms.update (peer := peer) (propose_terms (terms.disks peer) written)
    exact ⟨updated.disks, updated.queued⟩
  | send _ _ _ _ _ _ _ _ made => exact terms.sent made
  | receive append queued =>
    have updated := terms.update (peer := append.recipient)
      (receive_terms (terms.disks append.recipient) (terms.queued append queued))
    refine ⟨updated.disks, ?_⟩
    intro packet member
    unfold Cluster.handleAppend at member
    dsimp only at member
    split at member <;> exact terms.queued packet (by simpa using member)
  | matchReply append _ _ => exact terms.update (terms.disks append.sender)
  | commit peer index _ _ =>
    have updated := terms.update (peer := peer) (node := { before.nodes peer with committed := index })
      (terms.disks peer)
    exact ⟨updated.disks, updated.queued⟩
  | drop slot => exact ⟨terms.disks, fun append queued => terms.queued append
      ((List.eraseIdx_sublist before.network slot).subset queued)⟩
  | crash peer => exact terms.update (terms.disks peer)
  | restart peer => exact terms.update (terms.disks peer)
  | unchanged => exact terms

theorem Terms.failed_append {before after slot disk} (terms : Terms before)
    (taken : failAppend before slot disk = some after) : Terms after := by
  obtain ⟨append, stopped, queued, _, failed, rfl⟩ := failAppend_result taken
  have incoming := terms.queued append (List.mem_of_getElem? queued)
  exact terms.update (failed_append_terms (terms.disks append.recipient) incoming failed)

/-- Each reachable log is ordered and contains only terms the replica
has reached. This includes disks recovered after interrupted appends. -/
theorem StorageReached.disk_terms {voters cluster} (reached : StorageReached voters cluster) (peer : Peer) :
    OrderedTerms (cluster.nodes peer).hard.term (cluster.nodes peer).entries := by
  have sound : Terms cluster := by
    induction reached with
    | initial => exact ⟨fun _ => ⟨by simp, by simp⟩, by simp⟩
    | next _ _ taken ih => exact ih.step (step_facts taken)
    | appendFailure _ _ _ taken ih => exact ih.failed_append taken
  exact sound.disks peer

theorem disk_terms {voters cluster} (reached : Reached voters cluster) (peer : Peer) :
    OrderedTerms (cluster.nodes peer).hard.term (cluster.nodes peer).entries := reached.with_storage.disk_terms peer

/-- The last term is at least as new as the term of any entry on disk. -/
theorem OrderedTerms.entry_term_le_last {term entries} (order : OrderedTerms term entries)
    {entry : Entry} (stored : entry ∈ entries) : entry.term ≤ (entries.map Entry.term).getLastD 0 := by
  let terms := entries.map Entry.term
  have listed : entry.term ∈ terms := List.mem_map_of_mem stored
  obtain ⟨index, within, atIndex⟩ := List.mem_iff_getElem.mp listed
  have nonempty : terms ≠ [] := List.ne_nil_of_mem listed
  have atLast : terms.length - 1 < terms.length := by omega
  have ordered := (List.pairwise_cons.mp order.ordered).2
  have last : terms[terms.length - 1] = terms.getLastD 0 := by
    rw [List.getElem_length_sub_one_eq_getLast atLast]
    simp [terms, List.getLast?_eq_some_getLast nonempty]

  -- At the tip we can read the term directly. For an earlier entry use the ordering of the
  -- intervening terms.
  by_cases tip : index = terms.length - 1
  · subst index
    rw [← atIndex, last]
    exact UInt64.le_refl _
  · have earlier : index < terms.length - 1 := by omega
    have le := List.Pairwise.rel_getElem_of_lt within atLast ordered earlier
    simpa only [atIndex, last] using le

/-- A fresh candidate needs a newer last term or a log long enough to
reach the entry in that term. -/
theorem LogAtLeastAsCurrent.record_floor {candidate voter : List Entry} {term : UInt64} {offset : Nat} {entry : Entry}
    (compared : LogAtLeastAsCurrent candidate voter) (ordered : OrderedTerms term voter)
    (present : voter[offset]? = some entry) :
    entry.term < (candidate.map Entry.term).getLastD 0 ∨
      (entry.term = (candidate.map Entry.term).getLastD 0 ∧ offset < candidate.length) := by
  have low := ordered.entry_term_le_last (List.mem_of_getElem? present)
  rcases compared with newer | ⟨same, length⟩
  · exact Or.inl (UInt64.lt_of_le_of_lt low newer)
  · rw [same] at low
    rcases UInt64.lt_or_eq_of_le low with earlier | equal
    · exact Or.inl earlier
    · exact Or.inr ⟨equal, Nat.lt_of_lt_of_le ((List.getElem?_eq_some_iff.mp present).1) length⟩

theorem StorageReached.entry_term_le_tip {voters cluster} (reached : StorageReached voters cluster) (peer : Peer)
    {entry : Entry} (stored : entry ∈ (cluster.nodes peer).entries) : entry.term ≤ (cluster.nodes peer).hard.lastLogTerm := by
  rw [(reached.disk_tip peer).term]
  exact (reached.disk_terms peer).entry_term_le_last stored

/-- A term on disk never leads the durable term. The empty log uses zero. -/
theorem StorageReached.tip_term_le_term {voters cluster} (reached : StorageReached voters cluster) (peer : Peer) :
    (cluster.nodes peer).hard.lastLogTerm ≤ (cluster.nodes peer).hard.term := by
  let node := cluster.nodes peer
  rw [(reached.disk_tip peer).term]
  change (node.entries.map Entry.term).getLastD 0 ≤ node.hard.term
  by_cases empty : node.entries = []
  · simp [empty, UInt64.zero_le]
  · have present := List.getLast_mem empty
    have tip : (node.entries.map Entry.term).getLastD 0 = (node.entries.getLast empty).term := by
      simp [List.getLast?_eq_some_getLast empty]
    rw [tip]
    exact (reached.disk_terms peer).past _ present

theorem entry_term_le_tip {voters cluster} (reached : Reached voters cluster) (peer : Peer)
    {entry : Entry} (stored : entry ∈ (cluster.nodes peer).entries) : entry.term ≤ (cluster.nodes peer).hard.lastLogTerm :=
  reached.with_storage.entry_term_le_tip peer stored

theorem tip_term_le_term {voters cluster} (reached : Reached voters cluster) (peer : Peer) :
    (cluster.nodes peer).hard.lastLogTerm ≤ (cluster.nodes peer).hard.term :=
  reached.with_storage.tip_term_le_term peer

end QuorumKit.Raft.History
