import QuorumKit.ClusterHistory.Election.CommitVote
import QuorumKit.ClusterHistory.Election.PrefixChoice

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

namespace QuorumKit.ClusterHistory

private theorem from_initial {voters cluster} (reached : Reached voters cluster) : Continues voters {} cluster := by
  induction reached with
  | initial => exact .here
  | next _ action taken ih => exact .next ih action taken

private theorem prefix_entry {write : Proposal} {entries : List Entry}
    (has : write.prior ++ [write.entry] <+: entries) : entries[write.prior.length]? = some write.entry := by
  obtain ⟨suffix, full⟩ := has
  rw [← full, List.getElem?_append_left (by simp)]
  simp

private theorem QuorumCommit.later_wins_keep_prefix {voters before last record}
    (cert : QuorumCommit voters before record) (reached : Reached voters before)
    (path : Continues voters before last) (write : Proposal) (member : write ∈ before.proposals)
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
    have earlierLeader (atLeader : Cluster) (history : Continues voters atLeader last)
        (prior : Reached voters atLeader) (peer : Peer) (c : Campaign)
        (active : (atLeader.nodes peer).campaign = some c) (won : elected (.stable voters) c = true)
        (older : write.entry.term < (atLeader.nodes peer).hard.term)
        (younger : (atLeader.nodes peer).hard.term < win.campaign.term) :
        write.prior ++ [write.entry] <+: (atLeader.nodes peer).entries := by
      obtain ⟨owner, liveTerm, counted⟩ := active_campaign_identity prior peer c active
      obtain ⟨old, atWin, rfl⟩ := List.mem_map.mp (counted won)
      have oldTerm : old.campaign.term.toNat < n := by
        rw [← winTerm, liveTerm]
        exact UInt64.lt_iff_toNat_lt.mp younger
      have covered := earlier _ oldTerm old (victory_stays_in_history history atWin) rfl
        (by simpa only [← term, liveTerm] using older)
      have grew := victory_prefix_of_live_campaign prior atWin (by simpa only [owner] using active)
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
        proposal_follows_write (from_initial final) (by simp) present
      exact base ▸ earlierLeader atWrite history (fromBlank.reached .initial) other.leader c active won
        (writtenTerm.symm ▸ older) (writtenTerm.symm ▸ younger)

    obtain ⟨_, _, _, _, vote⟩ := cert.shared_vote reached path win.campaign (Victory.winner recorded) laterTerm
      write member term chosen sends
    have startHas := vote.compared.candidate_has_prefix vote.later write (proposal_stays_in_history path member)
      (prefix_entry vote.kept) proposals

    -- That grant was needed to win. On the path after it the election
    -- records this exact log. Its campaign has grown since it started.
    obtain ⟨action, taken⟩ := vote.taken
    obtain ⟨atWin, toWin, _, wonWith⟩ := vote.reached.with_storage.victory_follows_step taken vote.later.with_storage
      (fun old => vote.pending (Victory.winner old)) recorded
    exact wonWith.entries ▸ startHas.trans
      (vote.compared.with_storage.live_campaign_extends_start toWin wonWith.term (by simp [wonWith.live]))

/-- Every later leader was elected with the full committed prefix.
This holds even if the old leader recorded its commit after that
campaign won. The voter writes needed for commit still came first. -/
theorem leader_completeness {voters cluster} (reached : Reached voters cluster)
    (record : CommitRecord) (committed : record ∈ cluster.commits)
    (win : Victory) (elected : win ∈ cluster.victories) (later : record.term < win.campaign.term) :
    record.entries <+: win.entries := by
  obtain ⟨before, earlier, path, cert⟩ := committed_prefix_has_quorum reached record committed
  obtain ⟨write, member, term, chosen⟩ := cert.original_proposal earlier
  exact chosen ▸ cert.later_wins_keep_prefix earlier path write member term chosen _ win elected rfl later

/-- A leader's live log in a higher term contains the committed prefix.
The leader may have been active before the older leader recorded the
commit. Its winning log and that commit belong to the same history. -/
theorem live_leader_completeness_along {voters cluster last} (reached : Reached voters cluster)
    (path : Continues voters cluster last) (record : CommitRecord) (committed : record ∈ last.commits)
    (peer : Peer) (campaign : Campaign) (active : (cluster.nodes peer).campaign = some campaign)
    (won : elected (.stable voters) campaign = true) (later : record.term < campaign.term) :
    record.entries <+: (cluster.nodes peer).entries := by
  obtain ⟨owner, term, known⟩ := active_campaign_identity reached peer campaign active
  obtain ⟨win, member, same⟩ := List.mem_map.mp (known won)
  subst campaign
  have preserved := victory_prefix_of_live_campaign reached member (by simpa only [owner] using active)
    (by simpa only [owner] using term.symm)
  have recorded := victory_stays_in_history path member
  exact (leader_completeness (path.reached reached) record committed win recorded later).trans (owner ▸ preserved)

/-- A later leader that is still active has kept the committed prefix
through all steps since its win. -/
theorem live_leader_completeness {voters cluster} (reached : Reached voters cluster)
    (record : CommitRecord) (committed : record ∈ cluster.commits)
    (peer : Peer) (campaign : Campaign) (active : (cluster.nodes peer).campaign = some campaign)
    (won : elected (.stable voters) campaign = true) (later : record.term < campaign.term) :
    record.entries <+: (cluster.nodes peer).entries :=
  live_leader_completeness_along reached .here record committed peer campaign active won later

end QuorumKit.ClusterHistory
