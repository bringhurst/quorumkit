import QuorumKit.Raft.History.Election.CommitVote
import QuorumKit.Raft.History.Election.PrefixChoice

/-!
# Leader completeness with fixed voters

A leader that commits a prefix has a majority of durable writes through
an entry in its term. Order the later wins by term. For each win, follow
a shared voter from that write to its grant. Earlier wins have the
prefix by induction, so their appends could not erase it at the voter.
The candidate's log comparison then forces it to start with the prefix.
That log is still part of its disk when the campaign wins.
See §5.4.3 of the Raft paper.
-/

namespace QuorumKit.Raft.History

private theorem from_initial {voters cluster} (reached : StorageReached voters cluster) :
    StorageContinues voters {} cluster := by
  induction reached with
  | initial => exact .here
  | next _ action taken ih => exact .next ih action taken
  | appendFailure _ slot disk taken ih => exact .appendFailure ih slot disk taken

private theorem prefix_entry {write : Proposal} {entries : List Entry}
    (has : write.prior ++ [write.entry] <+: entries) : entries[write.prior.length]? = some write.entry := by
  obtain ⟨suffix, full⟩ := has
  rw [← full, List.getElem?_append_left (by simp)]
  simp

private theorem StorageQuorumCommit.later_wins_keep_prefix {voters before last record}
    (cert : StorageQuorumCommit voters before record) (reached : StorageReached voters before)
    (path : StorageContinues voters before last) (write : Proposal) (member : write ∈ before.proposals)
    (term : write.entry.term = record.term) (chosen : write.prior ++ [write.entry] = record.entries) :
    ∀ n : Nat, ∀ win ∈ last.victories, win.campaign.term.toNat = n → record.term < win.campaign.term →
      write.prior ++ [write.entry] <+: win.entries := by
  have final := path.reached reached
  intro n
  induction n using Nat.strongRecOn with
  | ind n earlier =>
    intro win recorded winTerm laterTerm

    -- At either a send or a proposal, use the log recorded when that
    -- earlier campaign won. Its current log still extends it.
    have earlierLeader (atLeader : Cluster) (history : StorageContinues voters atLeader last)
        (prior : StorageReached voters atLeader) (peer : Peer) (c : Campaign)
        (active : (atLeader.nodes peer).campaign = some c) (won : elected (.stable voters) c = true)
        (older : write.entry.term < (atLeader.nodes peer).hard.term)
        (younger : (atLeader.nodes peer).hard.term < win.campaign.term) :
        write.prior ++ [write.entry] <+: (atLeader.nodes peer).entries := by
      obtain ⟨owner, liveTerm, counted⟩ := prior.active_campaign_identity peer c active
      obtain ⟨old, atWin, rfl⟩ := List.mem_map.mp (counted won)
      have oldTerm : old.campaign.term.toNat < n := by
        rw [← winTerm, liveTerm]
        exact UInt64.lt_iff_toNat_lt.mp younger
      have covered := earlier _ oldTerm old (history.victory_stays_in_history atWin) rfl
        (by simpa only [← term, liveTerm] using older)
      have grew := prior.victory_prefix_of_live_campaign atWin (by simpa only [owner] using active)
        (by simpa only [owner] using liveTerm.symm)
      exact covered.trans (owner ▸ grew)

    have sends : EarlierSendsKeep voters last write win.campaign.term := by
      intro atSend prior history append source older younger
      obtain ⟨prev, count, made⟩ := source.made
      obtain ⟨_, _, sentTerm, _, _⟩ := Node.makeAppend_source made
      obtain ⟨c, active, won⟩ := source.electedSender
      exact earlierLeader atSend history prior append.sender c active won
        (sentTerm ▸ older) (sentTerm ▸ younger)

    have proposals : ∀ other ∈ last.proposals, write.entry.term < other.entry.term →
        other.entry.term < win.campaign.term → write.prior ++ [write.entry] <+: other.prior := by
      intro other present older younger
      obtain ⟨atWrite, fromBlank, history, writtenTerm, ⟨c, active, won⟩, base⟩ :=
        (from_initial final).proposal_follows_write (by simp) present
      exact base ▸ earlierLeader atWrite history (fromBlank.reached .initial) other.leader c active won
        (writtenTerm.symm ▸ older) (writtenTerm.symm ▸ younger)

    obtain ⟨_, _, _, _, vote⟩ := cert.shared_vote reached path win.campaign (Victory.winner recorded) laterTerm
      write member term chosen sends
    have startHas := vote.compared.candidate_has_prefix vote.later write (path.proposal_stays_in_history member)
      (prefix_entry vote.kept) proposals

    -- That grant was needed to win. On the path after it the election
    -- records this exact log. Its campaign has grown since it started.
    obtain ⟨action, taken⟩ := vote.taken
    obtain ⟨atWin, toWin, _, wonWith⟩ := vote.reached.victory_follows_step taken vote.later
      (fun old => vote.pending (Victory.winner old)) recorded
    exact wonWith.entries ▸ startHas.trans
      (vote.compared.live_campaign_extends_start toWin wonWith.term (by simp [wonWith.live]))

/-- Every later leader was elected with the full committed prefix.
This holds even if the old leader recorded its commit after that
campaign won. The voter writes needed for commit still came first. -/
theorem StorageReached.leader_completeness {voters cluster} (reached : StorageReached voters cluster)
    (record : CommitRecord) (committed : record ∈ cluster.commits)
    (win : Victory) (elected : win ∈ cluster.victories) (later : record.term < win.campaign.term) :
    record.entries <+: win.entries := by
  -- Recover the majority behind the commit and the original write at its last position.
  -- These are the two facts the election argument needs.
  obtain ⟨before, earlier, path, cert⟩ := reached.committed_prefix_has_quorum record committed
  obtain ⟨write, member, term, chosen⟩ := QuorumCommitFrom.original_proposal cert earlier
  exact chosen ▸ cert.later_wins_keep_prefix earlier path write member term chosen _ win elected rfl later

theorem leader_completeness {voters cluster} (reached : Reached voters cluster)
    (record : CommitRecord) (committed : record ∈ cluster.commits)
    (win : Victory) (elected : win ∈ cluster.victories) (later : record.term < win.campaign.term) :
    record.entries <+: win.entries :=
  reached.with_storage.leader_completeness record committed win elected later

/-- A leader's live log in a higher term contains the committed prefix.
The leader may have been active before the older leader recorded the
commit. Its winning log and that commit belong to the same history. -/
theorem StorageReached.live_leader_completeness_along {voters cluster last} (reached : StorageReached voters cluster)
    (path : StorageContinues voters cluster last) (record : CommitRecord) (committed : record ∈ last.commits)
    (peer : Peer) (campaign : Campaign) (active : (cluster.nodes peer).campaign = some campaign)
    (won : elected (.stable voters) campaign = true) (later : record.term < campaign.term) :
    record.entries <+: (cluster.nodes peer).entries := by
  obtain ⟨owner, term, known⟩ := reached.active_campaign_identity peer campaign active
  obtain ⟨win, member, same⟩ := List.mem_map.mp (known won)
  subst campaign
  have preserved := reached.victory_prefix_of_live_campaign member (by simpa only [owner] using active)
    (by simpa only [owner] using term.symm)
  have recorded := path.victory_stays_in_history member
  exact ((path.reached reached).leader_completeness record committed win recorded later).trans (owner ▸ preserved)

theorem live_leader_completeness_along {voters cluster last} (reached : Reached voters cluster)
    (path : Continues voters cluster last) (record : CommitRecord) (committed : record ∈ last.commits)
    (peer : Peer) (campaign : Campaign) (active : (cluster.nodes peer).campaign = some campaign)
    (won : elected (.stable voters) campaign = true) (later : record.term < campaign.term) :
    record.entries <+: (cluster.nodes peer).entries :=
  reached.with_storage.live_leader_completeness_along path.with_storage record committed peer campaign active won later

/-- A later leader that is still active has kept the committed prefix
through all steps since its win. -/
theorem live_leader_completeness {voters cluster} (reached : Reached voters cluster)
    (record : CommitRecord) (committed : record ∈ cluster.commits)
    (peer : Peer) (campaign : Campaign) (active : (cluster.nodes peer).campaign = some campaign)
    (won : elected (.stable voters) campaign = true) (later : record.term < campaign.term) :
    record.entries <+: (cluster.nodes peer).entries :=
  live_leader_completeness_along reached .here record committed peer campaign active won later

end QuorumKit.Raft.History
