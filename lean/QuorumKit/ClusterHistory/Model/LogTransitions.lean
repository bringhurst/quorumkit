import QuorumKit.ClusterHistory.Model

/-!
# Command writes in the cluster model

An election compares log tips. Replication copies the commands at those
positions. The two views must agree on which entries a follower keeps.
The term view lets the native driver plan a disk edit without copying the
commands into Lean. The command view lets a cluster proof name the
entries that survive the edit.
-/

namespace QuorumKit.ClusterHistory

/-- A leader adds exactly one command in its current term. Writing that
command leaves the leader's vote and campaign in place. -/
theorem Node.propose_writes_command {node next : Node} {voters : List Peer} {command : Nat}
    (written : node.propose voters command = some next) :
    next.entries = node.entries ++ [⟨node.hard.term, command⟩] ∧
      next.hard.term = node.hard.term ∧ next.hard.votedFor = node.hard.votedFor ∧
      next.campaign = node.campaign := by
  cases active : node.campaign with
  | none => simp [Node.propose, active] at written
  | some campaign =>
    by_cases won : elected (.stable voters) campaign = true
    · let replica : ReplicaState := { hard := node.hard, role := .leader (.stable voters) campaign won }
      simp [Node.propose, active, won] at written
      change (appendLocal replica maxTerm).bind _ = some next at written
      cases assigned : appendLocal replica maxTerm with
      | none => simp [assigned] at written
      | some updated =>
        have ⟨_, _, term, vote, _⟩ := appendLocal_extends replica updated maxTerm assigned
        simp [assigned] at written
        subst next
        exact ⟨rfl, term, vote, rfl⟩
    · simp [Node.propose, active, won] at written

private theorem Node.propose_keeps_progress {node next : Node} {voters : List Peer} {command : Nat}
    (written : node.propose voters command = some next) :
    next.committed = node.committed ∧ next.matchIndex = node.matchIndex := by
  unfold Node.propose at written
  cases active : node.campaign <;> simp [active] at written
  rename_i campaign
  obtain ⟨won, written⟩ := written
  let replica : ReplicaState := { hard := node.hard, role := .leader (.stable voters) campaign won }
  change (appendLocal replica maxTerm).bind _ = some next at written
  cases appended : appendLocal replica maxTerm <;> simp [appended] at written
  subst next
  exact ⟨rfl, rfl⟩

/-- A new command extends the log without changing any peer match. -/
theorem Node.propose_keeps_matches {node next : Node} {voters : List Peer} {command : Nat}
    (written : node.propose voters command = some next) (peer : Peer) : next.matchIndex peer = node.matchIndex peer :=
  congrFun (Node.propose_keeps_progress written).2 peer

/-- Writing a command does not commit it. -/
theorem Node.propose_keeps_committed {node next : Node} {voters : List Peer} {command : Nat}
    (written : node.propose voters command = some next) : next.committed = node.committed :=
  (Node.propose_keeps_progress written).1

/-- A replica cannot order a command without a winning campaign. The
history proof connects that campaign to a specific peer and term. -/
theorem Node.propose_uses_quorum {node next : Node} {voters : List Peer} {command : Nat}
    (written : node.propose voters command = some next) :
    ∃ campaign, node.campaign = some campaign ∧ elected (.stable voters) campaign = true := by
  cases active : node.campaign with
  | none => simp [Node.propose, active] at written
  | some campaign =>
    by_cases won : elected (.stable voters) campaign = true
    · exact ⟨campaign, rfl, won⟩
    · simp [Node.propose, active, won] at written

/-- Only a campaign in the reply's term can use its match. -/
theorem Node.countable_append_reply {node : Node} {voters : List Peer} {append : Append}
    (countable : node.canCountAppendReply voters append = true) :
    node.hard.term = append.term ∧ node.campaign.isSome = true := by
  cases active : node.campaign with
  | none => simp [Node.canCountAppendReply, active] at countable
  | some campaign =>
    simp [Node.canCountAppendReply, active] at countable
    exact ⟨countable.1.2, rfl⟩

/-- An append can advance the term without granting a vote. In the same
term, the old vote stays on disk. These are the two facts the election
history needs when an append arrives between two vote requests. -/
theorem Node.receiveAppend_preserves_vote (node : Node) (append : Append) :
    node.hard.term ≤ (node.receiveAppend append).hard.term ∧
      ((node.receiveAppend append).hard.term = node.hard.term →
        (node.receiveAppend append).hard.votedFor = node.hard.votedFor) := by
  exact ⟨stepAppend_term_monotone .., fun same => stepAppend_preserves_vote_in_term _ _ _ _ same⟩

/-- A successful append brings the follower to the term it acknowledges. -/
theorem Node.receiveAppend_accepted_term {node : Node} {append : Append} {edit : AppendEdit}
    (accepted : (node.planReceive append).2 = some edit) : (node.receiveAppend append).hard.term = append.term := by
  have current := stepAppend_accepts_current_term _ _ _ _ _ accepted
  have planned := (stepAppend_edit_of_current_term _ _ _ _ current).symm.trans accepted
  simp only [Node.receiveAppend, Node.planReceive, stepAppend, UInt64.not_lt.mpr current, ite_false, planned]
  split <;> rfl

/-- Receiving an append either keeps the old campaign for a stale message
or clears it because a leader has contacted this replica. -/
theorem Node.receiveAppend_campaign (node : Node) (append : Append) (c : Campaign)
    (active : (node.receiveAppend append).campaign = some c) : node.campaign = some c := by
  by_cases stale : append.term < node.hard.term
  · simpa [Node.receiveAppend, stale] using active
  · simp [Node.receiveAppend, stale] at active

/-- An append that leaves a campaign in place comes from an older term.
The follower ignores its log edit and keeps the disk state. -/
theorem Node.receiveAppend_campaign_keeps_log (node : Node) (append : Append) (c : Campaign)
    (active : (node.receiveAppend append).campaign = some c) :
    (node.receiveAppend append).hard = node.hard ∧ (node.receiveAppend append).entries = node.entries := by
  by_cases stale : append.term < node.hard.term
  · simp [Node.receiveAppend, Node.planReceive, stepAppend, stale]
  · simp [Node.receiveAppend, stale] at active

/-- The term check and term-only window do not change the keep and skip
counts of an accepted edit when it is used on full log entries. -/
theorem Node.planReceive_edit {node : Node} {append : Append} {edit : AppendEdit}
    (accepted : (node.planReceive append).2 = some edit) :
    planAppend Entry.term node.log append.request = some edit := by
  have current := stepAppend_accepts_current_term _ _ _ _ _ accepted
  rw [← planAppend_map_terms]
  exact (stepAppend_edit_of_current_term _ _ _ _ current).symm.trans accepted

/-- If the follower accepts a request, the commands on disk agree with
applying the reference merge to the old log and the delivered request.
This relates the representation of the edit to whole entries. Showing
that matching terms imply matching commands needs a cluster invariant. -/
theorem Node.receiveAppend_merges_entries {node : Node} {append : Append} {edit : AppendEdit}
    (accepted : (node.planReceive append).2 = some edit) :
    appendLog Entry.term node.log append.request = some
      { node.log with entries := (node.receiveAppend append).entries, committed := edit.committed } := by
  rw [← planAppend_applies, Node.planReceive_edit accepted]
  simp [Node.receiveAppend, accepted, Node.log, commandLog]

/-- A successful merge in a current term has a follower edit with the
same log and commit index. -/
theorem Node.receiveAppend_uses_merge {node : Node} {append : Append} {next : LogView Entry}
    (current : node.hard.term ≤ append.term) (merged : appendLog Entry.term node.log append.request = some next) :
    ∃ edit, (node.planReceive append).2 = some edit ∧ (node.receiveAppend append).log = next := by
  obtain ⟨edit, planned, log⟩ := Option.map_eq_some_iff.mp
    ((planAppend_applies Entry.term node.log append.request).trans merged)
  have accepted : (node.planReceive append).2 = some edit := by
    rw [Node.planReceive, stepAppend_edit_of_current_term _ _ _ _ current, planAppend_map_terms]
    exact planned
  refine ⟨edit, accepted, ?_⟩
  simpa [Node.log, commandLog, Node.receiveAppend, accepted] using log

/-- After an accepted append, the follower's disk covers the batch's
terms at the indices named by the sender. A heartbeat still needs the
matched boundary to be on disk. -/
theorem Node.receiveAppend_covers_terms {node : Node} {append : Append} {edit : AppendEdit}
    (accepted : (node.planReceive append).2 = some edit) :
    append.through ≤ (node.receiveAppend append).entries.length ∧
      append.request.entries.map Entry.term <+:
        ((node.receiveAppend append).entries.drop append.request.prevIndex).map Entry.term := by
  obtain ⟨boundary, terms⟩ := appendLog_covers_terms Entry.term (Node.receiveAppend_merges_entries accepted)
  simp only [Node.log, commandLog, Nat.sub_zero] at boundary terms
  have length := terms.length_le
  simp only [List.length_map, List.length_drop] at length
  exact ⟨by unfold Append.through; omega, terms⟩

theorem Node.receiveAppend_end_term {node : Node} {append : Append} {edit : AppendEdit}
    (accepted : (node.planReceive append).2 = some edit) :
    termAt Entry.term (node.receiveAppend append).log append.through = some (append.request.endTerm Entry.term) := by
  simpa [Append.through, termAt, Node.log, commandLog] using
    appendLog_covers_end_term Entry.term (Node.receiveAppend_merges_entries accepted)

/-- A follower keeps its known committed prefix. It can learn a new
commit only through the index the batch matched. -/
theorem Node.receiveAppend_committed {node : Node} {append : Append} {edit : AppendEdit}
    (accepted : (node.planReceive append).2 = some edit) :
    (node.receiveAppend append).committed = max node.committed (min append.request.leaderCommit append.through) ∧
      (node.receiveAppend append).entries.take node.committed = node.entries.take node.committed := by
  have merged := Node.receiveAppend_merges_entries accepted
  have kept := appendLog_keeps_committed Entry.term _ _ _ merged
  refine ⟨?_, by simpa [Node.log, commandLog] using kept⟩
  unfold appendLog at merged
  split at merged
  · simp only [Option.map_eq_some_iff] at merged
    obtain ⟨entries, _, same⟩ := merged
    exact (show (node.receiveAppend append).committed = edit.committed by simp [Node.receiveAppend, accepted]).trans
      (congrArg LogView.committed same).symm
  · contradiction

/-- A request carries the sender's known commit index at send time. -/
theorem Node.makeAppend_advertises_commit {node : Node} {sender recipient : Peer} {prev count : Nat} {append : Append}
    (sent : node.makeAppend sender recipient prev count = some append) : append.request.leaderCommit = node.committed := by
  cases boundary : termAt Entry.term node.log prev with
  | none => simp [Node.makeAppend, boundary] at sent
  | some term =>
    simp [Node.makeAppend, boundary] at sent
    subst append
    rfl

/-- The append term comes from the sender's durable state. The boundary
and batch come from a single log view. -/
theorem Node.makeAppend_source {node : Node} {sender recipient : Peer} {prev count : Nat} {append : Append}
    (sent : node.makeAppend sender recipient prev count = some append) :
    append.sender = sender ∧ append.recipient = recipient ∧ append.term = node.hard.term ∧
      termAt Entry.term node.log append.request.prevIndex = some append.request.prevTerm ∧
      append.request.entries = (node.entries.drop append.request.prevIndex).take count := by
  cases boundary : termAt Entry.term node.log prev with
  | none => simp [Node.makeAppend, boundary] at sent
  | some term =>
    simp [Node.makeAppend, boundary] at sent
    subst append
    exact ⟨rfl, rfl, rfl, boundary, rfl⟩

theorem Node.makeAppend_end_term {node : Node} {sender recipient : Peer} {prev count : Nat} {append : Append}
    (sent : node.makeAppend sender recipient prev count = some append) :
    termAt Entry.term node.log append.through = some (append.request.endTerm Entry.term) := by
  obtain ⟨_, _, _, previous, batch⟩ := Node.makeAppend_source sent
  apply termAt_append_end Entry.term previous
  rw [batch, List.map_take]
  simpa [Node.log, commandLog] using List.take_prefix count ((node.entries.drop append.request.prevIndex).map Entry.term)

/-- A packet gets its entries from the sender's disk at send time. Its
first entry follows `prev`, so a list offset in the packet adds to `prev`
to give the same list offset in the sender's log. -/
theorem Node.makeAppend_entry_source {node : Node} {sender recipient : Peer} {prev count index : Nat}
    {append : Append} {entry : Entry} (sent : node.makeAppend sender recipient prev count = some append)
    (present : append.request.entries[index]? = some entry) :
    node.entries[append.request.prevIndex + index]? = some entry := by
  cases boundary : termAt Entry.term node.log prev with
  | none => simp [Node.makeAppend, boundary] at sent
  | some term =>
    simp [Node.makeAppend, boundary] at sent
    subst append

    -- A batch can be shorter than the sender's suffix. Taking a prefix
    -- of that suffix leaves each included entry at the same offset.
    simp [List.getElem?_take, List.getElem?_drop] at present
    exact present.2

/-- A received entry has the same position and command it had on disk
before the merge or in the delivered packet. The packet may have been
queued before the sender's log changed. -/
theorem Node.receiveAppend_entry_source {node : Node} {append : Append} {index : Nat} {entry : Entry}
    (present : (node.receiveAppend append).entries[index]? = some entry) :
    node.entries[index]? = some entry ∨ (append.request.prevIndex ≤ index ∧
      append.request.entries[index - append.request.prevIndex]? = some entry) := by
  cases planned : (node.planReceive append).2 with
  | none =>
    left
    simpa [Node.receiveAppend, planned] using present
  | some edit =>
    have merged := Node.receiveAppend_merges_entries planned
    exact appendLog_entry_source Entry.term _ _ _ _ _ merged present

end QuorumKit.ClusterHistory
