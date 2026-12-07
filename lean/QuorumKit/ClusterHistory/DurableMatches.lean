import QuorumKit.ClusterHistory.Replication.Acknowledgment

/-!
# Durable matches

The leader keeps one match index per peer. A nonzero index means the
peer wrote the leader's prefix through that index in the leader's term.
We follow that write after the reply has been dropped or the peer has
changed terms. A leader needs this fact for each voter it counts toward
commit.
-/

namespace QuorumKit.ClusterHistory

/-- This replica's write in the current leader term contained the
leader's prefix through `index`. The replica may have changed since. -/
structure DurableMatch (voters : List Peer) (cluster : Cluster) (leader voter : Peer) (index : Nat) : Prop where
  fits : index ≤ (cluster.nodes leader).entries.length
  written : ∃ disk, Reached voters disk ∧ Continues voters disk cluster ∧
    (disk.nodes voter).hard.term = (cluster.nodes leader).hard.term ∧
    (cluster.nodes leader).entries.take index <+: (disk.nodes voter).entries

/-- Matching one index also matches every earlier prefix. -/
theorem DurableMatch.through {voters cluster leader voter earlier later}
    (matched : DurableMatch voters cluster leader voter later) (precedes : earlier ≤ later) :
    DurableMatch voters cluster leader voter earlier := by
  obtain ⟨disk, reached, path, term, covered⟩ := matched.written
  exact ⟨Nat.le_trans precedes matched.fits, disk, reached, path, term, (List.take_prefix_take_left precedes).trans covered⟩

private def SoundMatches (voters : List Peer) (cluster : Cluster) : Prop :=
  ∀ leader voter, 0 < (cluster.nodes leader).matchIndex voter →
    DurableMatch voters cluster leader voter ((cluster.nodes leader).matchIndex voter)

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

private theorem carry_match {voters before after action leader voter}
    (taken : step voters before action = some after) (kept : Carried (before.nodes leader) (after.nodes leader) voter)
    (matchAt : DurableMatch voters before leader voter ((before.nodes leader).matchIndex voter)) :
    DurableMatch voters after leader voter ((after.nodes leader).matchIndex voter) := by
  refine ⟨?_, ?_⟩
  · rw [kept.index]
    exact Nat.le_trans matchAt.fits kept.logPrefix.length_le
  · obtain ⟨disk, reached, earlier, voterTerm, matched⟩ := matchAt.written
    refine ⟨disk, reached, .next earlier action taken, voterTerm.trans kept.term.symm, ?_⟩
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

private theorem matches_next {voters before after action} (reached : Reached voters before)
    (known : SoundMatches voters before) (taken : step voters before action = some after) : SoundMatches voters after := by
  have carry := fun leader voter (keep : Carried (before.nodes leader) (after.nodes leader) voter)
    (positive : 0 < (after.nodes leader).matchIndex voter) =>
      carry_match taken keep (known leader voter (keep.index ▸ positive))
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
          obtain ⟨fits, disk, written, earlier, term, matched⟩ :=
            acknowledgment_matches_live_leader reached append queued sameTerm active
          have index : ((before.update append.sender (node.recordMatch append.recipient append.through)).nodes append.sender).matchIndex
                append.recipient = append.through := by
            simp [Cluster.update, Node.recordMatch, Nat.max_eq_right useNew]
          refine ⟨?_, ?_⟩
          · rw [index]
            simpa [Cluster.update, Node.recordMatch] using fits
          · refine ⟨disk, written, .next earlier action taken, ?_, ?_⟩
            · simpa [Cluster.update, Node.recordMatch] using term.trans sameTerm.symm
            · rw [index]
              simpa [Cluster.update, Node.recordMatch, ← matched] using List.take_prefix append.through (disk.nodes append.recipient).entries
        · apply carry append.sender append.recipient _ positive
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

private theorem reached_matches {voters cluster} (reached : Reached voters cluster) : SoundMatches voters cluster := by
  induction reached with
  | initial => simp [SoundMatches]
  | next prior _ taken ih => exact matches_next prior ih taken

/-- The leader's highest nonzero match for a voter is backed by a write
of the exact command prefix in this history. -/
theorem counted_match_is_durable {voters cluster} (reached : Reached voters cluster) (leader voter : Peer)
    (positive : 0 < (cluster.nodes leader).matchIndex voter) :
    DurableMatch voters cluster leader voter ((cluster.nodes leader).matchIndex voter) :=
  reached_matches reached leader voter positive

end QuorumKit.ClusterHistory
