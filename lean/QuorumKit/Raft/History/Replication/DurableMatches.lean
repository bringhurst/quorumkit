import QuorumKit.Raft.History.Replication.Acknowledgment

/-!
# Durable matches

The leader keeps one match index per peer. A nonzero index means the
peer wrote the leader's prefix through that index in the leader's term.
We follow that write after the reply has been dropped or the peer has
changed terms. A leader needs this fact for each voter it counts toward
commit.
-/

namespace QuorumKit.Raft.History

/-- This replica's write in the current leader term contained the
leader's prefix through `index`. The replica may have changed since. -/
structure DurableMatchFrom (earlier : Cluster → Cluster → Prop) (cluster : Cluster)
    (leader voter : Peer) (index : Nat) : Prop where
  fits : index ≤ (cluster.nodes leader).entries.length
  written : ∃ disk, earlier disk cluster ∧
    (disk.nodes voter).hard.term = (cluster.nodes leader).hard.term ∧
    (cluster.nodes leader).entries.take index <+: (disk.nodes voter).entries

abbrev DurableMatch (voters : List Peer) :=
  DurableMatchFrom (fun disk cluster => Reached voters disk ∧ Continues voters disk cluster)

abbrev StorageMatch (voters : List Peer) :=
  DurableMatchFrom (fun disk cluster => StorageReached voters disk ∧ StorageContinues voters disk cluster)

/-- Matching one index also matches every earlier prefix. -/
theorem DurableMatchFrom.through {history cluster leader voter earlier later}
    (matched : DurableMatchFrom history cluster leader voter later) (precedes : earlier ≤ later) :
    DurableMatchFrom history cluster leader voter earlier := by
  obtain ⟨disk, path, term, covered⟩ := matched.written
  exact ⟨Nat.le_trans precedes matched.fits, disk, path, term, (List.take_prefix_take_left precedes).trans covered⟩

theorem DurableMatch.through {voters cluster leader voter earlier later}
    (matched : DurableMatch voters cluster leader voter later) (precedes : earlier ≤ later) :
    DurableMatch voters cluster leader voter earlier :=
  DurableMatchFrom.through matched precedes

/-- Every positive match index names an earlier write in this history. -/
def SoundMatches (history : Cluster → Cluster → Prop) (cluster : Cluster) : Prop :=
  ∀ leader voter, 0 < (cluster.nodes leader).matchIndex voter →
    DurableMatchFrom history cluster leader voter ((cluster.nodes leader).matchIndex voter)

/-- A match can move to the next state if the term, score, and prefix
that it names still agree. Appending locally can extend the log. -/
private structure Carried (old next : Node) (voter : Peer) : Prop where
  index : next.matchIndex voter = old.matchIndex voter
  term : next.hard.term = old.hard.term
  logPrefix : old.entries <+: next.entries

private def KeepsMatches (old next : Node) : Prop :=
  ∀ voter, 0 < next.matchIndex voter → Carried old next voter

private theorem carried_same (node : Node) (voter : Peer) : Carried node node voter :=
  ⟨rfl, rfl, List.prefix_refl _⟩

private theorem keeps_update {cluster : Cluster} {peer node} (kept : KeepsMatches (cluster.nodes peer) node)
    (id : Peer) : KeepsMatches (cluster.nodes id) ((cluster.update peer node).nodes id) := by
  by_cases atPeer : id = peer
  · subst id
    simpa [Cluster.update] using kept
  · intro voter _
    simpa [Cluster.update, atPeer] using carried_same (cluster.nodes id) voter

private theorem carry_match {history : Cluster → Cluster → Prop} {before after leader voter}
    (follow : ∀ {disk}, history disk before → history disk after)
    (kept : Carried (before.nodes leader) (after.nodes leader) voter)
    (matchAt : DurableMatchFrom history before leader voter ((before.nodes leader).matchIndex voter)) :
    DurableMatchFrom history after leader voter ((after.nodes leader).matchIndex voter) := by
  refine ⟨?_, ?_⟩
  · rw [kept.index]
    exact Nat.le_trans matchAt.fits kept.logPrefix.length_le
  · obtain ⟨disk, earlier, voterTerm, matched⟩ := matchAt.written
    refine ⟨disk, follow earlier, voterTerm.trans kept.term.symm, ?_⟩
    obtain ⟨suffix, grew⟩ := kept.logPrefix
    rw [kept.index, ← grew, List.take_append_of_le_length matchAt.fits]
    exact matched

private theorem keeps_vote (cluster : Cluster) (peer : Peer) (request : VoteRequest) (leader : Peer) :
    KeepsMatches (cluster.nodes leader) ((cluster.handleRequest peer request).nodes leader) := by
  unfold Cluster.handleRequest
  dsimp only
  split <;> apply keeps_update
  all_goals
    intro voter positive
    dsimp only at positive
    split at positive
    · rename_i same
      by_cases active : (cluster.nodes peer).campaign.isSome = true
      · exact ⟨by simp [same, active], same, List.prefix_refl _⟩
      · simp [active] at positive
    · simp at positive

private theorem keeps_append (cluster : Cluster) (append : Append) (leader : Peer) :
    KeepsMatches (cluster.nodes leader) ((cluster.handleAppend append).nodes leader) := by
  apply keeps_update
  let node := cluster.nodes append.recipient
  intro voter positive
  cases active : (node.receiveAppend append).campaign with
  | none =>
    change 0 < (if (node.receiveAppend append).campaign.isSome then node.matchIndex else fun _ => 0) voter at positive
    simp [active] at positive
  | some campaign =>
    have kept := node.receiveAppend_campaign_keeps_log append campaign active
    refine ⟨?_, congrArg State.term kept.1, kept.2 ▸ List.prefix_refl _⟩
    change (if (node.receiveAppend append).campaign.isSome then node.matchIndex else fun _ => 0) voter = node.matchIndex voter
    simp [active]

private def MatchesReply (history : Cluster → Cluster → Prop) (before : Cluster) : Prop :=
  ∀ append, Message.acknowledged append ∈ before.network →
    (before.nodes append.sender).hard.term = append.term →
    (before.nodes append.sender).campaign.isSome = true →
    DurableMatchFrom history before append.sender append.recipient append.through

private theorem matches_next {history : Cluster → Cluster → Prop} {voters before after action}
    (known : SoundMatches history before) (reply : MatchesReply history before)
    (follow : ∀ {disk}, history disk before → history disk after)
    (taken : step voters before action = some after) : SoundMatches history after := by
  have carry := fun leader voter (keep : Carried (before.nodes leader) (after.nodes leader) voter)
    (positive : 0 < (after.nodes leader).matchIndex voter) =>
      carry_match (@follow) keep (known leader voter (keep.index ▸ positive))
  intro leader voter positive
  cases step_facts taken with
  | start peer _ _ _ =>
    by_cases atPeer : leader = peer
    · simp [Cluster.start, Cluster.saveCampaign, Cluster.update, atPeer] at positive
    · apply carry leader voter _ positive
      simpa [Cluster.start, Cluster.saveCampaign, Cluster.update, atPeer] using carried_same (before.nodes leader) voter
  | vote peer request _ => exact carry leader voter (keeps_vote before peer request leader voter positive) positive
  | grant grant campaign _ _ _ =>
    apply carry leader voter _ positive
    apply keeps_update (peer := grant.candidate) _ leader voter positive
    intro _ _
    exact ⟨rfl, rfl, List.prefix_refl _⟩
  | propose peer _ next written =>
    apply carry leader voter _ positive
    apply keeps_update (peer := peer) _ leader voter positive
    intro other _
    obtain ⟨entries, term, _, _⟩ := Node.propose_writes_command written
    refine ⟨?_, term, entries ▸ List.prefix_append _ _⟩
    exact Node.propose_keeps_matches written other
  | receive append _ => exact carry leader voter (keeps_append before append leader voter positive) positive
  | matchReply append queued countable =>
    by_cases sender : leader = append.sender
    · subst leader
      by_cases recipient : voter = append.recipient
      · subst voter
        let node := before.nodes append.sender
        by_cases useNew : node.matchIndex append.recipient ≤ append.through
        · -- The new score comes from a reply in this leader's term. The
          -- earlier follower write survives as part of this same history.
          obtain ⟨sameTerm, active⟩ := Node.countable_append_reply countable
          obtain ⟨fits, disk, earlier, term, matched⟩ := reply append queued sameTerm active
          have index : ((before.update append.sender (node.recordMatch append.recipient append.through)).nodes append.sender).matchIndex
                append.recipient = append.through := by
            simp [Cluster.update, Node.recordMatch, Nat.max_eq_right useNew]
          refine ⟨?_, ?_⟩
          · rw [index]
            simpa [Cluster.update, Node.recordMatch] using fits
          · refine ⟨disk, follow earlier, ?_, ?_⟩
            · simpa [Cluster.update, Node.recordMatch] using term
            · rw [index]
              simpa [Cluster.update, Node.recordMatch] using matched
        · apply carry append.sender append.recipient _ positive

          -- A delayed reply can cover fewer entries than we already counted. In that case
          -- the earlier evidence still covers the larger score.
          have keep : max (node.matchIndex append.recipient) append.through = node.matchIndex append.recipient :=
            Nat.max_eq_left (Nat.le_of_lt (Nat.lt_of_not_ge useNew))
          exact ⟨by simpa [Cluster.update, Node.recordMatch] using keep, by simp [Cluster.update, Node.recordMatch],
            by simp [Cluster.update, Node.recordMatch]⟩
      · apply carry append.sender voter _ positive
        exact ⟨by simp [Cluster.update, Node.recordMatch, recipient], by simp [Cluster.update, Node.recordMatch],
          by simp [Cluster.update, Node.recordMatch]⟩
    · apply carry leader voter _ positive
      simpa [Cluster.update, sender] using carried_same (before.nodes leader) voter
  | crash peer =>
    apply carry leader voter _ positive
    apply keeps_update (peer := peer) _ leader voter positive
    intro _ empty
    simp [Node.afterCrash] at empty
  | commit peer _ _ _ | restart peer =>
    apply carry leader voter _ positive
    apply keeps_update (peer := peer) _ leader voter positive
    intro _ _
    exact ⟨rfl, rfl, List.prefix_refl _⟩
  | send _ _ _ _ _ _ _ _ _ | drop _ | unchanged => exact carry leader voter (carried_same _ _) positive

private theorem reply_matches {voters before} (reached : Reached voters before) :
    MatchesReply (fun disk cluster => Reached voters disk ∧ Continues voters disk cluster) before := by
  intro append queued sameTerm active
  obtain ⟨fits, disk, prior, path, term, copied⟩ :=
    acknowledgment_matches_live_leader reached append queued sameTerm active
  exact ⟨fits, disk, ⟨prior, path⟩, term.trans sameTerm.symm, copied ▸ List.take_prefix ..⟩

private theorem reached_matches {voters cluster} (reached : Reached voters cluster) :
    SoundMatches (fun disk cluster => Reached voters disk ∧ Continues voters disk cluster) cluster := by
  induction reached with
  | initial => simp [SoundMatches]
  | next prior action taken ih =>
    exact matches_next ih (reply_matches prior) (fun atDisk => ⟨atDisk.1, .next atDisk.2 action taken⟩) taken

private theorem storage_reply_matches {voters before} (reached : StorageReached voters before) :
    MatchesReply (fun disk cluster => StorageReached voters disk ∧ StorageContinues voters disk cluster) before := by
  intro append queued sameTerm active
  obtain ⟨fits, disk, prior, path, term, copied⟩ :=
    reached.acknowledgment_matches_live_leader append queued sameTerm active
  exact ⟨fits, disk, ⟨prior, path⟩, term.trans sameTerm.symm, copied ▸ List.take_prefix ..⟩

private theorem storage_matches {voters cluster} (reached : StorageReached voters cluster) :
    SoundMatches (fun disk cluster => StorageReached voters disk ∧ StorageContinues voters disk cluster) cluster := by
  induction reached with
  | initial => simp [SoundMatches]
  | next prior action taken ih =>
    exact matches_next ih (storage_reply_matches prior) (fun atDisk => ⟨atDisk.1, .next atDisk.2 action taken⟩) taken
  | @appendFailure before _ _ slot disk taken ih =>
    obtain ⟨append, stopped, _, _, failed, rfl⟩ := failAppend_result taken
    intro leader voter positive
    have kept : KeepsMatches (before.nodes append.recipient) stopped := by
      intro _ matched
      simp [failed_append_clears_matches failed] at matched
    have carry := keeps_update kept leader voter positive
    exact carry_match (fun atDisk => ⟨atDisk.1, .appendFailure atDisk.2 slot disk taken⟩) carry
      (ih leader voter (carry.index ▸ positive))

/-- The leader's highest nonzero match for a voter is backed by a write
of the exact command prefix in this history. -/
theorem counted_match_is_durable {voters cluster} (reached : Reached voters cluster) (leader voter : Peer)
    (positive : 0 < (cluster.nodes leader).matchIndex voter) :
    DurableMatch voters cluster leader voter ((cluster.nodes leader).matchIndex voter) :=
  reached_matches reached leader voter positive

/-- A failed append drops the recipient's own scores. Matches held by
other replicas still describe writes at the steps that produced them. -/
theorem StorageReached.counted_match_is_durable {voters cluster} (reached : StorageReached voters cluster)
    (leader voter : Peer) (positive : 0 < (cluster.nodes leader).matchIndex voter) :
    StorageMatch voters cluster leader voter ((cluster.nodes leader).matchIndex voter) :=
  storage_matches reached leader voter positive

end QuorumKit.Raft.History
