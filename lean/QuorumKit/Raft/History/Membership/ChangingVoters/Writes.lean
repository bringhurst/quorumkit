import QuorumKit.Raft.History.Membership.ChangingVoters.Replication

/-!
# Trace log entries and match indexes to their writers
-/

namespace QuorumKit.Raft.History.Changing

/-! ## Voters and scores at a commit advance -/

/-- A leader uses its saved election to act and the latest configuration
on its disk to count replicas for commit. These can be different voter sets. -/
structure CommitChoice (rules : Rules) (before : Run) (record : CommitRecord) : Prop where
  election : ∃ campaign, (before.cluster.nodes record.leader).campaign = some campaign ∧
    elected (before.startingVoters record.leader) campaign = true
  advanced : (before.cluster.nodes record.leader).committed < record.index
  term : (before.cluster.nodes record.leader).hard.term = record.term
  chosen : record.entries = (before.cluster.nodes record.leader).entries.take record.index
  currentEntry : ∃ entry, (before.cluster.nodes record.leader).entries[record.index - 1]? = some entry ∧
    entry.term = record.term
  quorum : replicated (rules.membership (before.cluster.nodes record.leader)).configuration
    ((before.cluster.nodes record.leader).commitMatches record.leader) record.index = true

-- State of the writer at the step that records this commit.
def CommitAtWriter (run : Run) (record : CommitRecord) : Prop :=
  let node := run.cluster.nodes record.leader
  node.hard.term = record.term ∧ node.committed = record.index ∧ node.entries.take node.committed = record.entries

private theorem Run.commit_choice {rules : Rules} {before after : Run} {peer : Peer} {record : CommitRecord}
    (taken : before.commit rules peer = some after) (added : record ∈ after.cluster.commits)
    (new : record ∉ before.cluster.commits) :
    record.leader = peer ∧ CommitChoice rules before record ∧ CommitAtWriter after record := by
  cases role : (before.replica rules peer).role <;> simp [Run.commit, role] at taken
  rename_i voters campaign won
  obtain ⟨_, rfl⟩ := taken
  let node := before.cluster.nodes peer
  let state := before.replica rules peer
  let index := commitAsLeader state (node.commitMatches peer) node.committed node.indexedTerms
  let cluster := if node.committed < index then before.cluster.recordCommit peer index else before.cluster
  have member : record ∈ cluster.commits := by
    change record ∈ (match (membershipCommitted state index).role with
      | .follower => cluster.update peer { cluster.nodes peer with campaign := none, matchIndex := fun _ => 0 }
      | _ => cluster).commits at added
    split at added <;> exact added
  by_cases advanced : node.committed < index
  · simp only [cluster, advanced, ite_true, Cluster.recordCommit, List.mem_cons] at member
    rcases member with rfl | old
    · obtain ⟨membership, active, current, quorum⟩ := commitAsLeader_has_certificate _ _ _ _ advanced
      rw [Run.activeMembership_from_disk active] at quorum
      have ballot := congrArg Role.ballot role
      rw [Run.replica_ballot] at ballot
      have electedHere : node.campaign = some campaign ∧ voters = before.startingVoters peer := by
        cases atDisk : node.campaign <;> simp [node, atDisk, Role.ballot] at ballot
        exact ⟨by simp [ballot.2], ballot.1.symm⟩
      have current : (index, node.hard.term) ∈ node.indexedTerms := by
        simpa only [state, Run.replica_hard] using current

      -- The leader counts positions and terms. Look up the full entry at that position so
      -- we can also compare commands.
      obtain ⟨⟨entry, position⟩, onDisk, same⟩ := List.mem_map.mp current
      obtain ⟨indexEq, entryTerm⟩ := Prod.mk.inj same
      refine ⟨rfl, ⟨⟨campaign, electedHere.1, electedHere.2 ▸ won⟩, advanced, rfl, rfl,
        ⟨entry, indexEq ▸ (List.mk_mem_zipIdx_iff_le_and_getElem?_sub.mp onDisk).2, entryTerm⟩, quorum⟩, ?_⟩
      change CommitAtWriter { before with cluster := match (membershipCommitted state index).role with
        | .follower => cluster.update peer { cluster.nodes peer with campaign := none, matchIndex := fun _ => 0 }
        | _ => cluster } _
      cases (membershipCommitted state index).role <;>
        simp [CommitAtWriter, cluster, advanced, Cluster.recordCommit, Cluster.update, node]
    · exact (new old).elim
  · exact (new (by simpa [cluster, advanced] using member)).elim

/-- A local write extends the writer log in the term of its ballot.
This covers a configuration record that survives a failed sync. -/
structure LocalWrite (rules : Rules) (before after : Run) (write : Proposal) : Prop where
  added : after.cluster.proposals = write :: before.cluster.proposals
  prior : write.prior = (before.cluster.nodes write.leader).entries
  term : write.entry.term = (before.cluster.nodes write.leader).hard.term
  leader : ∃ voters campaign won, (before.replica rules write.leader).role = .leader voters campaign won
  written : (after.cluster.nodes write.leader).entries = write.prior ++ [write.entry]
  durableTerm : (after.cluster.nodes write.leader).hard.term = write.entry.term
  planned : (rules.decode write.entry.command).configuration ≠ none →
    ∃ change next, before.planConfiguration rules write.leader write.entry.command change = some next
  other : ∀ peer, peer ≠ write.leader →
    (after.cluster.nodes peer).entries = (before.cluster.nodes peer).entries

theorem LocalWrite.campaign {rules : Rules} {before after : Run} {write : Proposal}
    (recorded : LocalWrite rules before after write) :
    ∃ voters campaign, (before.cluster.nodes write.leader).campaign = some campaign ∧
      elected voters campaign = true := by
  obtain ⟨voters, campaign, won, role⟩ := recorded.leader
  have ballot : (before.replica rules write.leader).role.ballot = some (voters, campaign) := by
    simp [role, Role.ballot]
  have projected := congrArg (Option.map Prod.snd) ballot
  exact ⟨voters, campaign, by simpa [Run.replica_ballot, Option.map_map, Function.comp_def] using projected, won⟩

private theorem Run.wrote_local {rules : Rules} (before : Run) (peer : Peer) (command : Nat)
    (next : ReplicaState) (stops : Bool)
    (term : next.hard.term = (before.cluster.nodes peer).hard.term)
    (leader : ∃ voters campaign won, (before.replica rules peer).role = .leader voters campaign won)
    (planned : (rules.decode command).configuration ≠ none →
      ∃ change replica, before.planConfiguration rules peer command change = some replica) :
    ∃ write, LocalWrite rules before
      (if stops then (before.writeLocal peer command next).stop peer else before.writeLocal peer command next) write := by
  refine ⟨⟨peer, (before.cluster.nodes peer).entries, ⟨(before.cluster.nodes peer).hard.term, command⟩⟩, ?_⟩
  cases stops <;>
    exact ⟨rfl, rfl, rfl, leader,
      by simp [Run.writeLocal, Cluster.recordProposal, Run.stop, Cluster.update, Node.afterCrash],
      by simpa [Run.writeLocal, Cluster.recordProposal, Run.stop, Cluster.update, Node.afterCrash] using term,
      planned, fun id other => by simp [Run.writeLocal, Cluster.recordProposal, Run.stop, Cluster.update, other]⟩

inductive AppendChange (node : Node) (append : Append) : Node → Prop where
  | received : AppendChange node append (node.receiveAppend append)
  | interrupted {stopped : Node} {disk : AppendDisk} :
      node.afterFailedAppend append disk = some stopped → AppendChange node append stopped

private theorem AppendChange.entries_from {before after : Node} {append : Append}
    (change : AppendChange before append after) :
    after.entries <+: before.entries ∨ after.entries <+: (before.receiveAppend append).entries := by
  cases change with
  | received => exact Or.inr (List.prefix_refl _)
  | @interrupted stopped disk failed =>
    cases disk with
    | unchanged | termAndVote =>
      simp [Node.afterFailedAppend] at failed
      exact Or.inl (failed.2 ▸ List.prefix_refl _)
    | cut => exact Or.inl (failed_cut_prefix failed)
    | suffix => exact Or.inr (failed_suffix_prefix failed)

theorem AppendChange.log_unchanged_or_term {before after : Node} {append : Append}
    (change : AppendChange before append after) : after.entries = before.entries ∨ after.hard.term = append.term := by
  cases change with
  | received =>
    cases planned : (before.planReceive append).2 with
    | none => exact Or.inl (by simp [Node.receiveAppend, planned])
    | some _ => exact Or.inr (Node.receiveAppend_accepted_term planned)
  | interrupted failed => exact failed_append_preserves_log_or_sets_term failed

theorem AppendChange.entries_of_ballot {before after : Node} {append : Append}
    (change : AppendChange before append after) (active : after.campaign = some campaign) :
    after.entries = before.entries := by
  cases change with
  | received => exact (before.receiveAppend_campaign_keeps_log append campaign active).2
  | interrupted failed => simp [failed_append_ends_campaign failed] at active

theorem AppendChange.keeps_prefix {before after sender : Node} {append : Append}
    (change : AppendChange before append after) {prev count : Nat} {entries : List Entry}
    (made : sender.makeAppend append.sender append.recipient prev count = some append)
    (copied : entries <+: before.entries) (compatible : entries <+: sender.entries ∨ sender.entries <+: entries) :
    entries <+: after.entries := by
  cases change with
  | received => exact Node.receiveAppend_keeps_shared_prefix made copied compatible
  | interrupted failed => exact failed_append_keeps_shared_prefix made copied compatible failed

-- A failed append can leave a prefix of either log. Only a local write
-- introduces a record that was absent from both disk and the network.
inductive DiskChanges (rules : Rules) (before after : Run) : Prop where
  | same : after.cluster.proposals = before.cluster.proposals →
      (∀ peer, (after.cluster.nodes peer).entries = (before.cluster.nodes peer).entries) → DiskChanges rules before after
  | localWrite {write : Proposal} : LocalWrite rules before after write → DiskChanges rules before after
  | append {append : Append} : after.cluster.proposals = before.cluster.proposals →
      Message.append append ∈ before.cluster.network →
      (∀ peer, peer ≠ append.recipient → (after.cluster.nodes peer).entries = (before.cluster.nodes peer).entries) →
      AppendChange (before.cluster.nodes append.recipient) append (after.cluster.nodes append.recipient) →
      DiskChanges rules before after

def commitsThrough (records : List CommitRecord) (term : UInt64) : List CommitRecord :=
  records.filter fun record => record.term ≤ term

private theorem commitsThrough_subset {old next : List CommitRecord} {earlier later : UInt64}
    (keeps : old ⊆ next) (terms : earlier ≤ later) : commitsThrough old earlier ⊆ commitsThrough next later := by
  intro record member
  obtain ⟨past, term⟩ := List.mem_filter.mp member
  exact List.mem_filter.mpr ⟨keeps past, decide_eq_true (UInt64.le_trans (of_decide_eq_true term) terms)⟩

def LearnedPrefix (commits : List CommitRecord) (node : Node) : Prop :=
  CommittedPrefix (commitsThrough commits node.hard.term) node.committed node.entries

def DiskCommits (cluster : Cluster) : Prop :=
  ∀ peer, LearnedPrefix cluster.commits (cluster.nodes peer)

def ReceivedCommits (cluster : Cluster) : Prop :=
  ∀ append, Message.append append ∈ cluster.network →
    LearnedPrefix cluster.commits ((cluster.nodes append.recipient).receiveAppend append)

private theorem DiskCommits.update {cluster : Cluster} (known : DiskCommits cluster) {peer : Peer} {node : Node}
    (changed : LearnedPrefix cluster.commits node) : DiskCommits (cluster.update peer node) := by
  intro id
  by_cases same : id = peer
  · simpa [Cluster.update, same] using changed
  · simpa [Cluster.update, same] using known id

private theorem Run.writeLocal_keeps_commits (run : Run) (peer : Peer) (command : Nat) (next : ReplicaState)
    (known : DiskCommits run.cluster) (term : (run.cluster.nodes peer).hard.term = next.hard.term) :
    DiskCommits (run.writeLocal peer command next).cluster :=
  known.update (peer := peer) (by
    unfold LearnedPrefix
    rw [← term]
    exact CommittedPrefix.extend (known peer) (List.prefix_append _ _))

private theorem Run.stop_clears_commit (run : Run) (peer : Peer) (known : DiskCommits run.cluster) :
    DiskCommits (run.stop peer).cluster :=
  known.update (by simp [LearnedPrefix, CommittedPrefix, Node.afterCrash])

-- An index can go back to zero when the replica stops and drops its ballot.
def IndexProgress (before after : Cluster) : Prop :=
  ∀ peer, (before.nodes peer).committed ≤ (after.nodes peer).committed ∨
    (after.nodes peer).committed = 0 ∧ (after.nodes peer).campaign = none

private theorem Run.configuration_write {rules : Rules} {before after : Run} {peer command change result}
    (taken : before.configure rules peer command change result = some after) :
    DiskChanges rules before after ∧ after.cluster.commits = before.cluster.commits ∧
      (DiskCommits before.cluster → DiskCommits after.cluster) ∧ IndexProgress before.cluster after.cluster := by
  cases plan : before.planConfiguration rules peer command change with
  | none => simp [Run.configure, plan] at taken
  | some next =>
    have appended := (Run.configurationPlan plan).1
    have term := (appendMembership_preserves_vote appended).1
    obtain ⟨_, _, active, _, _, _⟩ := appendMembership_has_plan _ _ _ _ _ appended
    have leader : ∃ voters campaign won, (before.replica rules peer).role = .leader voters campaign won := by
      cases role : (before.replica rules peer).role <;> simp [activeMembership, role] at active
      exact ⟨_, _, _, rfl⟩
    have written := fun stops => before.wrote_local peer command next stops
      (by simpa only [Run.replica_hard] using term) leader (fun _ => ⟨change, next, plan⟩)
    have keep := fun known => before.writeLocal_keeps_commits peer command next known
      (by simpa only [Run.replica_hard] using term.symm)
    cases result with
    | synced =>
      simp [Run.configure, plan] at taken
      subst after
      obtain ⟨_, recorded⟩ := written false
      refine ⟨.localWrite recorded, rfl, keep, ?_⟩
      intro id
      by_cases same : id = peer <;> simp [Run.writeLocal, Cluster.recordProposal, Cluster.update, same]
    | failed survives =>
      cases survives <;> simp [Run.configure, plan] at taken <;> subst after
      · refine ⟨.same rfl ?_, rfl, before.stop_clears_commit peer, ?_⟩ <;> intro id <;>
          by_cases same : id = peer <;> simp [Run.stop, Cluster.update, Node.afterCrash, same]
      · obtain ⟨_, recorded⟩ := written true
        refine ⟨.localWrite recorded, rfl, fun known =>
          (before.writeLocal peer command next).stop_clears_commit peer (keep known), ?_⟩
        intro id
        by_cases same : id = peer <;> simp [Run.writeLocal, Cluster.recordProposal, Run.stop, Cluster.update, Node.afterCrash, same]

structure StepWrites (rules : Rules) (before after : Run) (event : Event) : Prop where
  disks : DiskChanges rules before after
  commits : ∀ record ∈ after.cluster.commits,
    record ∈ before.cluster.commits ∨
      event = .commit record.leader ∧ CommitChoice rules before record ∧ CommitAtWriter after record
  keeps_commits : before.cluster.commits ⊆ after.cluster.commits
  learns_commit : DiskCommits before.cluster → ReceivedCommits before.cluster → DiskCommits after.cluster
  index_progress : IndexProgress before.cluster after.cluster

theorem StepWrites.proposals {rules : Rules} {before after : Run} {event : Event}
    (writes : StepWrites rules before after event) :
    after.cluster.proposals = before.cluster.proposals ∨ ∃ write, LocalWrite rules before after write := by
  cases writes.disks with
  | same proposals _ | append proposals _ _ _ => exact Or.inl proposals
  | localWrite written => exact Or.inr ⟨_, written⟩

private theorem StepWrites.noNewCommits {rules : Rules} {before after : Run} {event : Event}
    (disks : DiskChanges rules before after) (commits : after.cluster.commits = before.cluster.commits)
    (learns : DiskCommits before.cluster → ReceivedCommits before.cluster → DiskCommits after.cluster)
    (index : IndexProgress before.cluster after.cluster) : StepWrites rules before after event :=
  ⟨disks, fun _ member => Or.inl (commits ▸ member), commits ▸ List.Subset.refl _, learns, index⟩

private theorem StepWrites.unchanged {rules : Rules} {before after : Run} {event : Event}
    (proposals : after.cluster.proposals = before.cluster.proposals)
    (commits : after.cluster.commits = before.cluster.commits)
    (entries : ∀ peer, (after.cluster.nodes peer).entries = (before.cluster.nodes peer).entries)
    (terms : ∀ peer, (before.cluster.nodes peer).hard.term ≤ (after.cluster.nodes peer).hard.term)
    (index : ∀ peer, (after.cluster.nodes peer).committed = (before.cluster.nodes peer).committed ∨
      (after.cluster.nodes peer).committed = 0 ∧ (after.cluster.nodes peer).campaign = none) :
    StepWrites rules before after event := by
  refine .noNewCommits (.same proposals entries) commits ?_ ?_
  · intro known _ peer
    rcases index peer with same | ⟨cleared, _⟩
    · exact (known peer).carry (commitsThrough_subset (commits ▸ List.Subset.refl _) (terms peer))
        same (by rw [entries peer])
    · simp [LearnedPrefix, CommittedPrefix, cleared]
  · intro peer
    exact (index peer).imp (fun same => Nat.le_of_eq same.symm) id

private theorem Run.commit_keeps_commits {rules : Rules} {before after : Run} {peer : Peer}
    (taken : before.commit rules peer = some after) :
    before.cluster.commits ⊆ after.cluster.commits ∧ (DiskCommits before.cluster → DiskCommits after.cluster) ∧
      IndexProgress before.cluster after.cluster := by
  unfold Run.commit at taken
  dsimp only at taken
  split at taken
  · split at taken
    · contradiction
    · cases Option.some.inj taken
      let node := before.cluster.nodes peer

      -- Compute the leader's decision on its local replica. Only an advance adds a new
      -- record to the cluster history.
      let state := before.replica rules peer
      let index := commitAsLeader state (node.commitMatches peer) node.committed node.indexedTerms
      let committed := if node.committed < index then before.cluster.recordCommit peer index else before.cluster
      have keeps : before.cluster.commits ⊆ committed.commits := by
        unfold committed
        split
        · exact fun _ member => List.mem_cons_of_mem _ member
        · exact List.Subset.refl _
      have learns (known : DiskCommits before.cluster) : DiskCommits committed := by
        unfold committed
        split
        · rename_i advanced
          obtain ⟨_, _, current, _⟩ := commitAsLeader_has_certificate _ _ _ _ advanced
          obtain ⟨⟨entry, offset⟩, atIndex, equal⟩ := List.mem_map.mp current
          have present := (List.mk_mem_zipIdx_iff_le_and_getElem?_sub.mp atIndex).2
          have position := (Prod.mk.inj equal).1
          have within : index ≤ node.entries.length := by
            have fits := (List.getElem?_eq_some_iff.mp present).choose
            omega
          intro id positive
          by_cases same : id = peer
          · subst id
            refine ⟨_, List.mem_filter.mpr ⟨List.mem_cons_self, ?_⟩, ?_, ?_⟩
            · simp [Cluster.recordCommit, Cluster.update]
            · have lower : index ≤ min index (before.cluster.nodes peer).entries.length :=
                Nat.le_min.mpr ⟨Nat.le_refl _, within⟩
              simpa [Cluster.recordCommit, Cluster.update] using lower
            · simpa [Cluster.recordCommit, Cluster.update, List.take_take] using List.take_prefix index node.entries
          · exact CommittedPrefix.carry (known id)
              (commitsThrough_subset (fun _ member => List.mem_cons_of_mem _ member)
                (by simp [Cluster.recordCommit, Cluster.update, same]))
              (by simp [Cluster.recordCommit, Cluster.update, same])
              (by simp [Cluster.recordCommit, Cluster.update, same]) positive
        · exact known
      have advances (id : Peer) : (before.cluster.nodes id).committed ≤ (committed.nodes id).committed := by
        unfold committed
        split
        · rename_i advanced
          by_cases same : id = peer
          · subst id
            exact (by simpa [Cluster.recordCommit, Cluster.update] using Nat.le_of_lt advanced)
          · simp [Cluster.recordCommit, Cluster.update, same]
        · exact Nat.le_refl _
      split
      · refine ⟨keeps, fun known => (learns known).update (learns known peer), ?_⟩
        intro id
        exact Or.inl (by by_cases same : id = peer <;> simpa [Cluster.update, same] using advances id)
      · exact ⟨keeps, learns, fun id => Or.inl (advances id)⟩
  · contradiction

theorem step_writes {rules : Rules} {before after : Run} {event : Event}
    (taken : step rules before event = some after) : StepWrites rules before after event := by
  have terms := fun peer => (step_progress taken peer).term
  cases event <;> simp only [step] at taken
  case commit peer =>
    obtain ⟨keeps, learns, advances⟩ := Run.commit_keeps_commits taken
    refine ⟨?_, ?_, keeps, fun known _ => learns known, advances⟩
    · cases role : (before.replica rules peer).role <;> simp [Run.commit, role] at taken
      obtain ⟨_, rfl⟩ := taken
      split <;> split <;> refine .same rfl ?_ <;> intro id <;> by_cases same : id = peer <;>
        simp [Cluster.recordCommit, Cluster.update, same]
    · intro record member
      by_cases older : record ∈ before.cluster.commits
      · exact Or.inl older
      · obtain ⟨rfl, choice, atWriter⟩ := Run.commit_choice taken member older
        exact Or.inr ⟨rfl, choice, atWriter⟩
  case start peer write =>
    have entries := fun id => congrArg Prod.fst (Run.start_keeps_disk_log taken id)
    cases online : (before.cluster.nodes peer).online with
    | false => simp [Run.start, online] at taken
    | true =>
      cases saved : writeCampaign (before.replica rules peer) rules.base (rules.slots (before.cluster.nodes peer))
          peer maxTerm write with
      | none => simp [Run.start, online, saved] at taken
      | some result =>
        cases live : result.live <;> simp [Run.start, online, saved, live] at taken <;> subst after <;>
          refine .unchanged rfl rfl entries terms ?_ <;> intro id <;> by_cases same : id = peer <;>
          simp [Run.saveBallot, Cluster.update, Node.afterCrash, same]
  case request =>
    obtain ⟨_, delivered, rfl⟩ := Run.request_result taken
    obtain ⟨proposals, commits⟩ := deliverVote_keeps_writes delivered
    exact .unchanged proposals commits (fun id => congrArg Prod.fst (deliverVote_keeps_disk_log delivered id)) terms
      (fun id => (deliverVote_log_and_commit delivered id).2)
  case reply slot =>
    have entries := fun id => congrArg Prod.fst (step_vote_keeps_disk_log (event := .reply slot) trivial taken id)
    obtain ⟨grant, _, rfl⟩ := Run.reply_result taken
    refine .unchanged rfl rfl entries terms ?_
    intro id
    by_cases same : id = grant.candidate <;> simp [Run.saveBallot, Cluster.update, same]
  case propose peer command =>
    cases admitted : before.admitProposal rules peer command <;>
      cases assigned : appendLocal (before.replica rules peer) maxTerm <;>
      simp [Run.propose, admitted, assigned] at taken
    subst after
    have term := (appendLocal_extends _ _ _ assigned).2.2.1

    -- Find the leader responsible for assigning this position. Its ballot identifies the
    -- election behind the write.
    have leader : ∃ voters campaign won, (before.replica rules peer).role = .leader voters campaign won := by
      cases role : (before.replica rules peer).role <;> simp [appendLocal, role] at assigned
      exact ⟨_, _, _, rfl⟩
    obtain ⟨_, recorded⟩ := before.wrote_local peer command _ false
      (by simpa only [Run.replica_hard] using term) leader
      (fun configuration => (configuration (Run.admitted_proposal_is_not_configuration admitted)).elim)
    refine .noNewCommits (.localWrite recorded) rfl (fun known _ =>
      before.writeLocal_keeps_commits peer command _ known (by simpa only [Run.replica_hard] using term.symm)) ?_
    intro id
    by_cases same : id = peer <;> simp [Run.writeLocal, Cluster.recordProposal, Cluster.update, same]
  case configure | failConfigure =>
    obtain ⟨disks, commits, learns, index⟩ := Run.configuration_write taken
    exact .noNewCommits disks commits (fun known _ => learns known) index
  case send peer recipient prev count =>
    cases role : (before.replica rules peer).role <;>
      cases packet : (before.cluster.nodes peer).makeAppend peer recipient prev count <;>
      simp [Run.send, role, packet] at taken
    obtain ⟨_, rfl⟩ := taken
    exact .unchanged rfl rfl (fun _ => rfl) terms (fun _ => Or.inl rfl)
  case append slot =>
    obtain ⟨cluster, received, rfl⟩ := Option.map_eq_some_iff.mp taken
    cases selected : before.cluster.network[slot]? with
    | none => simp [History.step, selected] at received
    | some packet =>
      cases packet with
      | append append =>
        cases online : (before.cluster.nodes append.recipient).online <;>
          simp [History.step, selected, online] at received
        subst cluster
        refine .noNewCommits (.append rfl (List.mem_of_getElem? selected) ?_ ?_) rfl ?_ ?_
        · intro id other
          simp [Cluster.handleAppend, Cluster.update, other]
        · simpa [Cluster.handleAppend, Cluster.update] using
            (@AppendChange.received (before.cluster.nodes append.recipient) append)
        · intro known received
          exact known.update (peer := append.recipient) (received append (List.mem_of_getElem? selected))
        · intro id
          by_cases same : id = append.recipient
          · subst id
            let node := before.cluster.nodes append.recipient
            refine Or.inl ?_
            simp only [Cluster.handleAppend, Cluster.update, ite_true]
            cases planned : (node.planReceive append).2 with
            | none =>
              change node.committed ≤ (node.receiveAppend append).committed
              simp [Node.receiveAppend, planned]
            | some edit =>
              rw [(Node.receiveAppend_committed planned).1]
              exact Nat.le_max_left ..
          · simp [Cluster.handleAppend, Cluster.update, same]
      | _ => simp [History.step, selected] at received
  case failAppend slot disk =>
    obtain ⟨_, received, rfl⟩ := Option.map_eq_some_iff.mp taken
    obtain ⟨append, _, selected, _, failed, rfl⟩ := failAppend_result received
    refine .noNewCommits (.append rfl (List.mem_of_getElem? selected) ?_ ?_) rfl ?_ ?_
    · intro id other
      simp [Cluster.update, other]
    · simpa [Cluster.update] using AppendChange.interrupted failed
    · intro known _
      exact known.update (by simp [LearnedPrefix, CommittedPrefix, failed_append_forgets_commit failed])
    · intro id
      by_cases same : id = append.recipient <;>
        simp [Cluster.update, same, failed_append_forgets_commit failed, failed_append_ends_campaign failed]
  case count slot =>
    cases selected : before.cluster.network[slot]? with
    | none => simp [Run.count, selected] at taken
    | some packet =>
      cases packet with
      | acknowledged append =>
        cases role : (before.replica rules append.sender).role <;> simp [Run.count, selected, role] at taken
        obtain ⟨_, rfl⟩ := taken
        refine .unchanged rfl rfl ?_ terms ?_ <;> intro id <;>
          by_cases same : id = append.sender <;> simp [Cluster.update, Node.recordMatch, same]
      | _ => simp [Run.count, selected] at taken
  case drop =>
    cases Option.some.inj taken
    exact .unchanged rfl rfl (fun _ => rfl) terms (fun _ => Or.inl rfl)
  case crash peer =>
    cases Option.some.inj taken
    refine .unchanged rfl rfl ?_ terms ?_ <;> intro id <;>
      by_cases same : id = peer <;> simp [Cluster.update, Node.afterCrash, same]
  case restart peer =>
    obtain ⟨_, opened, rfl⟩ := Option.map_eq_some_iff.mp taken
    simp only [History.step] at opened
    split at opened
    · contradiction
    · cases Option.some.inj opened
      refine .unchanged rfl rfl ?_ terms ?_ <;> intro id <;>
        by_cases same : id = peer <;> simp [Cluster.update, same]

private theorem StepWrites.keeps_proposals {rules : Rules} {before after : Run} {event : Event}
    (writes : StepWrites rules before after event) : before.cluster.proposals ⊆ after.cluster.proposals := by
  intro write member
  rcases writes.proposals with same | ⟨_, localWrite⟩
  · exact same ▸ member
  · rw [localWrite.added]
    exact List.mem_cons_of_mem _ member

theorem Continues.keeps_proposals {rules : Rules} {before after : Run}
    (later : Continues rules before after) : before.cluster.proposals ⊆ after.cluster.proposals := by
  induction later with
  | here => exact List.Subset.refl _
  | next _ _ taken ih => exact ih.trans (step_writes taken).keeps_proposals

private theorem Continues.local_write_after {rules : Rules} {earlier last : Run} {write : Proposal}
    (path : Continues rules earlier last) (absent : write ∉ earlier.cluster.proposals)
    (recorded : write ∈ last.cluster.proposals) :
    ∃ before after, Continues rules earlier before ∧ LocalWrite rules before after write := by
  induction path with
  | here => exact (absent recorded).elim
  | next prior _ taken known =>
    rcases (step_writes taken).proposals with same | ⟨_, written⟩
    · exact known (same ▸ recorded)
    · rw [written.added] at recorded
      rcases List.mem_cons.mp recorded with rfl | old
      · exact ⟨_, _, prior, written⟩
      · exact known old

/-- A replica with a live ballot has not moved its commit index backwards
since an earlier point in that ballot's term. -/
theorem Continues.commit_index_in_campaign {rules : Rules} {before after : Run}
    (path : Continues rules before after) (peer : Peer)
    (term : (before.cluster.nodes peer).hard.term = (after.cluster.nodes peer).hard.term)
    (active : (after.cluster.nodes peer).campaign.isSome = true) :
    (before.cluster.nodes peer).committed ≤ (after.cluster.nodes peer).committed := by
  induction path with
  | here => exact Nat.le_refl _
  | @next middle last prior event taken known =>
    have progress := step_progress taken peer
    have same := UInt64.le_antisymm progress.term (term ▸ (prior.progress peer).term)
    obtain ⟨campaign, saved⟩ := Option.isSome_iff_exists.mp active
    have priorActive := (progress.campaign same.symm campaign saved).1
    have earlier := known (term.trans same.symm) priorActive
    rcases (step_writes taken).index_progress peer with next | ⟨_, cleared⟩
    · exact Nat.le_trans earlier next
    · simp [cleared] at active

/-- The prefix known at the earlier point in the term is still covered
by the live ballot's commit index. -/
theorem Continues.commit_prefix_in_campaign {rules : Rules} {before after : Run}
    (path : Continues rules before after) (peer : Peer) {campaign : Campaign}
    (term : (before.cluster.nodes peer).hard.term = (after.cluster.nodes peer).hard.term)
    (active : (after.cluster.nodes peer).campaign = some campaign) :
    (before.cluster.nodes peer).entries.take (before.cluster.nodes peer).committed <+:
      (after.cluster.nodes peer).entries.take (after.cluster.nodes peer).committed := by
  have grows := ((path.progress peer).campaign term.symm campaign active).2
  have index := path.commit_index_in_campaign peer term (by simp [active])
  have within := (List.take_prefix (before.cluster.nodes peer).committed _).trans grows
  have length : ((before.cluster.nodes peer).entries.take (before.cluster.nodes peer).committed).length ≤
      (after.cluster.nodes peer).committed := Nat.le_trans (by simp [Nat.min_le_left]) index
  exact List.prefix_iff_eq_take.mpr (by rw [List.take_take, Nat.min_eq_left length, ← List.prefix_iff_eq_take.mp within])

/-- Each recorded commit stays in the history as replicas change. -/
theorem Continues.keeps_commits {rules : Rules} {before after : Run}
    (later : Continues rules before after) : before.cluster.commits ⊆ after.cluster.commits := by
  induction later with
  | here => exact List.Subset.refl _
  | next _ _ taken ih => exact ih.trans (step_writes taken).keeps_commits

private theorem Issued.carry {earlier later : List Proposal} {offset entry}
    (known : Issued earlier offset entry) (kept : earlier ⊆ later) : Issued later offset entry := by
  obtain ⟨write, member, index, record⟩ := known
  exact ⟨write, kept member, index, record⟩

private theorem entry_from_prefix {shorter longer : List Entry} {offset : Nat} {entry : Entry}
    (initial : shorter <+: longer) (present : shorter[offset]? = some entry) :
    longer[offset]? = some entry := by
  obtain ⟨within, equal⟩ := List.getElem?_eq_some_iff.mp present
  exact (List.prefix_iff_getElem?.mp initial offset within).trans (congrArg some equal)

private structure EntryOrigins (run : Run) : Prop where
  disk : ∀ peer offset entry, (run.cluster.nodes peer).entries[offset]? = some entry →
    Issued run.cluster.proposals offset entry
  queued : ∀ append, Message.append append ∈ run.cluster.network →
    ∀ offset entry, append.request.entries[offset]? = some entry →
      Issued run.cluster.proposals (append.request.prevIndex + offset) entry

private theorem EntryOrigins.step {rules : Rules} {before after : Run} {event : Event}
    (known : EntryOrigins before) (taken : Changing.step rules before event = some after) : EntryOrigins after := by
  have writes := step_writes taken
  have disk peer (offset : Nat) entry (present : (before.cluster.nodes peer).entries[offset]? = some entry) :=
    Issued.carry (known.disk peer offset entry present) writes.keeps_proposals
  constructor
  · intro peer offset entry present
    cases writes.disks with
    | same _ entries => exact disk peer offset entry (entries peer ▸ present)
    | @localWrite write recorded =>
      by_cases writer : peer = write.leader
      · subst peer
        rw [recorded.written, List.getElem?_append] at present
        split at present
        · exact disk write.leader offset entry (recorded.prior ▸ present)
        · have index : offset = write.prior.length := by
            obtain ⟨within, _⟩ := List.getElem?_eq_some_iff.mp present
            simp at within
            omega
          have equal : write.entry = entry := by simpa [index] using present
          exact ⟨write, recorded.added ▸ List.mem_cons_self, index.symm, equal⟩
      · exact disk peer offset entry (recorded.other peer writer ▸ present)
    | @append append _ queued other kept =>
      by_cases recipient : peer = append.recipient
      · subst peer
        rcases kept.entries_from with old | received
        · exact disk append.recipient offset entry (entry_from_prefix old present)
        · rcases Node.receiveAppend_entry_source (entry_from_prefix received present) with old | ⟨within, incoming⟩
          · exact disk append.recipient offset entry old
          · have origin := known.queued append queued (offset - append.request.prevIndex) entry incoming
            rw [Nat.add_sub_of_le within] at origin
            exact Issued.carry origin writes.keeps_proposals
      · exact disk peer offset entry (other peer recipient ▸ present)
  · intro append queued offset entry present
    cases packet_source taken queued with
    | queued old => exact Issued.carry (known.queued append old offset entry present) writes.keeps_proposals
    | append added =>
      obtain ⟨sent, _, _, _, _, made, network⟩ := Run.sent_append_source taken

      -- Identify the packet at the head of the queue. We can now use the sender's log at
      -- the moment it built that packet.
      have equal := Message.append.inj (List.cons.inj (network.symm.trans added)).1
      cases equal
      exact disk _ _ _ (Node.makeAppend_entry_source made present)

private theorem Reached.entry_origins {rules : Rules} {run : Run} (reached : Reached rules run) : EntryOrigins run := by
  induction reached with
  | initial => exact ⟨by simp, by simp⟩
  | next _ _ taken ih => exact ih.step taken

/-- An entry in a live ballot's term was written by that replica. A
higher-term campaign starts with older entries. An append from another
leader cannot edit the log and keep the ballot live. -/
theorem Reached.live_term_entry_is_local {rules : Rules} {run : Run} (reached : Reached rules run)
    (peer : Peer) {campaign : Campaign} (active : (run.cluster.nodes peer).campaign = some campaign)
    {offset : Nat} {entry : Entry} (present : (run.cluster.nodes peer).entries[offset]? = some entry)
    (term : entry.term = (run.cluster.nodes peer).hard.term) :
    ∃ write ∈ run.cluster.proposals, write.leader = peer ∧ write.prior.length = offset ∧ write.entry = entry := by
  induction reached generalizing campaign with
  | initial => simp at active
  | @next before after prior event taken known =>
    have step := step_writes taken
    have progress := step_progress taken peer
    have earlier (old : (before.cluster.nodes peer).entries[offset]? = some entry) :
        ∃ write ∈ after.cluster.proposals, write.leader = peer ∧ write.prior.length = offset ∧ write.entry = entry := by
      have lower := (prior.disk_terms peer).past entry (List.mem_of_getElem? old)
      have same := UInt64.le_antisymm progress.term (term ▸ lower)
      obtain ⟨saved, priorActive⟩ := Option.isSome_iff_exists.mp (progress.campaign same.symm campaign active).1
      obtain ⟨write, member, writer, index, content⟩ := known priorActive old (term.trans same.symm)
      exact ⟨write, step.keeps_proposals member, writer, index, content⟩
    cases step.disks with
    | same _ entries => exact earlier (entries peer ▸ present)
    | @localWrite write recorded =>
      by_cases writer : peer = write.leader
      · subst peer
        rw [recorded.written, List.getElem?_append] at present
        split at present
        · exact earlier (recorded.prior ▸ present)
        · have index : offset = write.prior.length := by
            obtain ⟨within, _⟩ := List.getElem?_eq_some_iff.mp present
            simp at within
            omega
          exact ⟨write, recorded.added ▸ List.mem_cons_self, rfl, index.symm, by simpa [index] using present⟩
      · exact earlier (recorded.other peer writer ▸ present)
    | @append append _ _ other change =>
      by_cases recipient : peer = append.recipient
      · subst peer
        exact earlier (change.entries_of_ballot active ▸ present)
      · exact earlier (other peer recipient ▸ present)

/-- Every durable record comes from an original write at the same
index. This includes records copied by an append whose sync failed. -/
theorem Reached.disk_entry_origin {rules : Rules} {run : Run} (reached : Reached rules run)
    {peer : Peer} {offset : Nat} {entry : Entry} (present : (run.cluster.nodes peer).entries[offset]? = some entry) :
    Issued run.cluster.proposals offset entry :=
  reached.entry_origins.disk peer offset entry present

/-- An append in flight names original writes even if its sender has
since stopped or changed its log. -/
theorem Reached.queued_entry_origin {rules : Rules} {run : Run} (reached : Reached rules run)
    {append : Append} (queued : Message.append append ∈ run.cluster.network)
    {offset : Nat} {entry : Entry} (present : append.request.entries[offset]? = some entry) :
    Issued run.cluster.proposals (append.request.prevIndex + offset) entry :=
  reached.entry_origins.queued append queued offset entry present

structure PrefixOrigins (run : Run) : Prop where
  disk : ∀ peer, Traces run.cluster.proposals (run.cluster.nodes peer).entries
  queued : ∀ append, Message.append append ∈ run.cluster.network →
    ∃ source, Traces run.cluster.proposals source ∧ BatchSource append source ∧
      CommittedPrefix (commitsThrough run.cluster.commits append.term) append.request.leaderCommit source
  commits : DiskCommits run.cluster

private theorem PrefixOrigins.received {run : Run} (known : PrefixOrigins run)
    (unique : UniqueWrites run.cluster.proposals) {append : Append} (queued : Message.append append ∈ run.cluster.network) :
    let node := run.cluster.nodes append.recipient
    Traces run.cluster.proposals (node.receiveAppend append).entries ∧
      LearnedPrefix run.cluster.commits (node.receiveAppend append) := by
  let node := run.cluster.nodes append.recipient
  obtain ⟨source, senderLog, batch, advertised⟩ := known.queued append queued
  have receiverLog := known.disk append.recipient
  have accepted (edit : AppendEdit) (planned : (node.planReceive append).2 = some edit) :=
    Node.accepted_batch batch (Traces.agree unique receiverLog senderLog) planned
  have kept := CommittedPrefix.carry (known.commits append.recipient)
    (commitsThrough_subset (List.Subset.refl _) (node.receiveAppend_preserves_vote append).1) rfl rfl
  cases planned : (node.planReceive append).2 with
  | none =>
    simp only [Node.receiveAppend, show ((run.cluster.nodes append.recipient).planReceive append).2 = none from planned,
      LearnedPrefix, Option.elim] at ⊢ kept
    exact ⟨receiverLog, kept⟩
  | some edit =>
    refine ⟨?_, Node.receiveAppend_knows_commit kept ((Node.receiveAppend_accepted_term planned).symm ▸ advertised)
      (fun edit planned => (accepted edit planned).covered)⟩
    rcases (accepted edit planned).origin with old | replacement
    · exact old.symm ▸ receiverLog
    · exact traces_of_prefix senderLog replacement

private theorem PrefixOrigins.step {rules : Rules} {before after : Run} {event : Event}
    (known : PrefixOrigins before) (taken : Changing.step rules before event = some after)
    (unique : UniqueWrites before.cluster.proposals) : PrefixOrigins after := by
  have writes := step_writes taken
  have disk := fun peer => (known.disk peer).carry writes.keeps_proposals
  constructor
  · intro peer
    cases writes.disks with
    | same _ entries => exact (entries peer).symm ▸ disk peer
    | @localWrite write recorded =>
      by_cases writer : peer = write.leader
      · subst peer
        rw [recorded.added, recorded.written]
        exact Traces.append_write write (recorded.prior.symm ▸ known.disk write.leader)
      · exact (recorded.other peer writer).symm ▸ disk peer
    | @append append _ queued other kept =>
      by_cases recipient : peer = append.recipient
      · subst peer
        rcases kept.entries_from with old | received
        · exact traces_of_prefix (disk append.recipient) old
        · exact traces_of_prefix ((known.received unique queued).1.carry writes.keeps_proposals) received
      · exact (other peer recipient).symm ▸ disk peer
  · intro append queued
    cases packet_source taken queued with
    | queued old =>
      -- For a packet still in flight, keep the original log slice even if the sender has
      -- already appended more entries.
      obtain ⟨source, log, batch, advertised⟩ := known.queued append old
      exact ⟨source, log.carry writes.keeps_proposals, batch,
        advertised.carry (commitsThrough_subset writes.keeps_commits (UInt64.le_refl _)) rfl rfl⟩
    | append added =>
      obtain ⟨sent, _, _, _, _, made, network⟩ := Run.sent_append_source taken
      have equal := Message.append.inj (List.cons.inj (network.symm.trans added)).1
      cases equal
      obtain ⟨_, _, term, boundary, batch⟩ := Node.makeAppend_source made
      refine ⟨_, disk _, ⟨boundary, _, batch⟩, ?_⟩
      rw [Node.makeAppend_advertises_commit made, term]
      exact CommittedPrefix.carry (known.commits _)
        (commitsThrough_subset writes.keeps_commits (UInt64.le_refl _)) rfl rfl
  · exact writes.learns_commit known.commits (fun _ queued => (known.received unique queued).2)

theorem Reached.prefix_origins {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) : PrefixOrigins run := by
  induction reached with
  | initial => exact ⟨by simp [Traces], by simp, by simp [DiskCommits, LearnedPrefix, CommittedPrefix]⟩
  | next _ _ taken ih =>
    have prior := unique.of_subset (step_writes taken).keeps_proposals
    exact (ih prior).step taken prior

/-- Under original-write uniqueness, an index learned from a successful
append names part of a leader commit with the same records on this disk. -/
theorem Reached.node_commit_has_prefix {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) (peer : Peer) :
    CommittedPrefix run.cluster.commits (run.cluster.nodes peer).committed (run.cluster.nodes peer).entries :=
  CommittedPrefix.carry ((reached.prefix_origins unique).commits peer) (fun _ member => (List.mem_filter.mp member).1) rfl rfl

/-- A replica learns commits only from leaders in its term or an older
term. The part it learned can end before the end of the leader commit. -/
theorem Reached.learned_commit_term {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) (peer : Peer)
    (positive : 0 < (run.cluster.nodes peer).committed) :
    let node := run.cluster.nodes peer
    ∃ record ∈ run.cluster.commits, record.term ≤ node.hard.term ∧
      node.committed ≤ record.entries.length ∧ record.entries.take node.committed <+: node.entries := by
  obtain ⟨record, member, fits, covers⟩ := (reached.prefix_origins unique).commits peer positive
  obtain ⟨recorded, term⟩ := List.mem_filter.mp member
  exact ⟨record, recorded, of_decide_eq_true term, fits, covers⟩

/-- If a term and offset name one writer's entry throughout the run,
then the disk logs with that term and offset share the full prefix.
The premise concerns original writes, including writes lost from disk. -/
theorem Reached.log_matching_of_unique_writes {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) (a b : Peer) :
    TermPrefixesAgree (run.cluster.nodes a).entries (run.cluster.nodes b).entries :=
  Traces.agree unique ((reached.prefix_origins unique).disk a) ((reached.prefix_origins unique).disk b)

/-- Under the original-write uniqueness premise, the matched index
identifies the whole leader prefix on the follower's disk at acceptance.
The follower's current disk need not still contain it. -/
theorem Reached.match_score_has_prefix {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) (leader voter : Peer) {campaign : Campaign}
    (active : (run.cluster.nodes leader).campaign = some campaign)
    (positive : 0 < (run.cluster.nodes leader).matchIndex voter) :
    ∃ written, Reached rules written ∧ Continues rules written run ∧
      (written.cluster.nodes voter).hard.term = (run.cluster.nodes leader).hard.term ∧
      (run.cluster.nodes leader).entries.take ((run.cluster.nodes leader).matchIndex voter) <+:
        (written.cluster.nodes voter).entries := by
  obtain ⟨_, _, written, slot, append, count, _, saved, accepted, later, _, _, term, score,
    senderEnd, followerEnd, followerTerm⟩ := reached.match_score_follows_reply leader voter active positive
  have path := (Continues.next accepted (.count slot) count).trans later
  have trace := (saved.prefix_origins (unique.of_subset path.keeps_proposals)).disk voter
  have agree := Traces.agree unique ((reached.prefix_origins unique).disk leader) (trace.carry path.keeps_proposals)
  have prefixEq := agree.through append.through (append.request.endTerm Entry.term) senderEnd followerEnd
  refine ⟨written, saved, path, followerTerm.trans term, ?_⟩
  rw [← score, prefixEq]
  exact List.take_prefix _ _

def WrittenPrefix (write : Proposal) : List Entry := write.prior ++ [write.entry]

structure WriteIndexes (run : Run) : Prop where
  atWriter : ∀ write ∈ run.cluster.proposals, write.AtWriter (run.cluster.nodes write.leader)
  ordered : ∀ a ∈ run.cluster.proposals, ∀ b ∈ run.cluster.proposals,
    a.leader = b.leader → a.entry.term = b.entry.term → a.prior.length ≤ b.prior.length →
    WrittenPrefix a <+: WrittenPrefix b

private theorem WriteIndexes.step {rules : Rules} {before after : Run} {event : Event}
    (known : WriteIndexes before) (taken : Changing.step rules before event = some after) : WriteIndexes after := by
  have carry := fun write member => (known.atWriter write member).advance (step_progress taken write.leader)
  rcases (step_writes taken).proposals with same | ⟨new, written⟩
  · exact ⟨fun write member => carry write (same ▸ member), same.symm ▸ known.ordered⟩
  have grows : ∀ old ∈ before.cluster.proposals, old.leader = new.leader → old.entry.term = new.entry.term →
      WrittenPrefix old <+: new.prior := by
    intro old member writer term
    have prior := known.atWriter old member
    rw [writer] at prior
    rw [written.prior]
    obtain ⟨_, campaign, active, _⟩ := written.campaign
    exact prior.2 (term.trans written.term) (by simp [active])
  refine ⟨?_, ?_⟩
  · intro write member
    rw [written.added] at member
    rcases List.mem_cons.mp member with rfl | old
    · simp [Proposal.AtWriter, written.durableTerm, written.written]
    · exact carry write old
  · rw [written.added]
    intro a first b second writer term position
    rcases List.mem_cons.mp first with rfl | oldA <;> rcases List.mem_cons.mp second with rfl | oldB
    · exact List.prefix_refl _
    · have length := (grows b oldB writer.symm term.symm).length_le
      simp [WrittenPrefix] at length
      omega
    · exact (grows a oldA writer term).trans (List.prefix_append _ _)
    · exact known.ordered a oldA b oldB writer term position

theorem Reached.write_indexes {rules : Rules} {run : Run} (reached : Reached rules run) : WriteIndexes run := by
  induction reached with
  | initial => exact ⟨by simp, by simp⟩
  | next _ _ taken ih => exact ih.step taken

/-- A live campaign still has its original entries at their written
indices. Losing the ballot ends this promise even if the term stays. -/
theorem Reached.write_prefix_at_live_campaign {rules : Rules} {run : Run} (reached : Reached rules run)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals)
    (term : write.entry.term = (run.cluster.nodes write.leader).hard.term)
    (active : (run.cluster.nodes write.leader).campaign.isSome = true) :
    write.prior ++ [write.entry] <+: (run.cluster.nodes write.leader).entries :=
  (reached.write_indexes.atWriter write recorded).2 term active

/-- A queued append from the same writer in the same term names a log
comparable to the original write. A message sent before the write names
an earlier part of the prefix. A send after the write includes it. -/
theorem Reached.queued_append_compares_writer_prefix_along {rules : Rules} {run last : Run} (reached : Reached rules run)
    (history : Continues rules run last) {append : Append} (queued : Message.append append ∈ run.cluster.network)
    {write : Proposal} (recorded : write ∈ last.cluster.proposals)
    (writer : append.sender = write.leader) (term : append.term = write.entry.term) :
    ∃ before, Reached rules before ∧ Continues rules before run ∧
      (∃ prev count, (before.cluster.nodes append.sender).makeAppend append.sender append.recipient prev count = some append) ∧
      (write.prior ++ [write.entry] <+: (before.cluster.nodes append.sender).entries ∨
        (before.cluster.nodes append.sender).entries <+: write.prior ++ [write.entry]) := by
  obtain ⟨before, _, _, _, atSend, later, ⟨prev, count, sent, made⟩, _, _, _, _⟩ :=
    reached.queued_append_has_leader queued
  have path := (Continues.next .here _ sent).trans later
  have writerTerm := (Node.makeAppend_source made).2.2.1.symm.trans term
  refine ⟨before, atSend, path, ⟨prev, count, made⟩, ?_⟩
  by_cases had : write ∈ before.cluster.proposals
  · left
    rw [writer]
    have active : (before.cluster.nodes append.sender).campaign.isSome = true := by
      cases role : (before.replica rules append.sender).role <;> simp [step, Run.send, role] at sent
      have ballot := congrArg Role.ballot role
      rw [Run.replica_ballot] at ballot
      cases saved : (before.cluster.nodes append.sender).campaign <;> simp [saved, Role.ballot] at ballot ⊢
    exact atSend.write_prefix_at_live_campaign had (writer ▸ writerTerm.symm) (writer ▸ active)
  · right
    obtain ⟨atWrite, _, earlier, written⟩ := (path.trans history).local_write_after had recorded
    obtain ⟨_, active, live, _⟩ := written.campaign
    have same := written.term.symm.trans (writer ▸ writerTerm).symm
    have grows := ((earlier.progress write.leader).campaign same active live).2
    rw [← written.prior] at grows
    exact writer.symm ▸ grows.trans (List.prefix_append _ _)

theorem Reached.queued_append_compares_writer_prefix {rules : Rules} {run : Run} (reached : Reached rules run)
    {append : Append} (queued : Message.append append ∈ run.cluster.network)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals)
    (writer : append.sender = write.leader) (term : append.term = write.entry.term) :
    ∃ before, Reached rules before ∧ Continues rules before run ∧
      (∃ prev count, (before.cluster.nodes append.sender).makeAppend append.sender append.recipient prev count = some append) ∧
      (write.prior ++ [write.entry] <+: (before.cluster.nodes append.sender).entries ∨
        (before.cluster.nodes append.sender).entries <+: write.prior ++ [write.entry]) :=
  reached.queued_append_compares_writer_prefix_along .here queued recorded writer term

/-- A replay from the same writer cannot replace a prefix that it wrote
in this term. The receiver may not know its commit index yet. -/
theorem Reached.same_writer_append_keeps_prefix {rules : Rules} {run after : Run} (reached : Reached rules run)
    {append : Append} {slot : Nat} (selected : run.cluster.network[slot]? = some (.append append))
    (taken : step rules run (.append slot) = some after)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals)
    (writer : append.sender = write.leader) (term : append.term = write.entry.term)
    (copied : write.prior ++ [write.entry] <+: (run.cluster.nodes append.recipient).entries) :
    write.prior ++ [write.entry] <+: (after.cluster.nodes append.recipient).entries := by
  obtain ⟨_, _, _, ⟨_, _, made⟩, comparable⟩ :=
    reached.queued_append_compares_writer_prefix (List.mem_of_getElem? selected) recorded writer term
  have kept := Node.receiveAppend_keeps_shared_prefix made copied comparable
  cases online : (run.cluster.nodes append.recipient).online <;>
    simp [step, History.step, selected, online] at taken
  subst after
  simpa [Cluster.handleAppend, Cluster.update] using kept

/-- The prefix survives a replay that stops after the cut or leaves an
incomplete replacement suffix. No reply is needed for the argument. -/
theorem Reached.failed_same_writer_append_keeps_prefix {rules : Rules} {run after : Run} (reached : Reached rules run)
    {append : Append} {slot : Nat} {disk : AppendDisk} (selected : run.cluster.network[slot]? = some (.append append))
    (taken : step rules run (.failAppend slot disk) = some after)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals)
    (writer : append.sender = write.leader) (term : append.term = write.entry.term)
    (copied : write.prior ++ [write.entry] <+: (run.cluster.nodes append.recipient).entries) :
    write.prior ++ [write.entry] <+: (after.cluster.nodes append.recipient).entries := by
  obtain ⟨_, _, _, ⟨_, _, made⟩, comparable⟩ :=
    reached.queued_append_compares_writer_prefix (List.mem_of_getElem? selected) recorded writer term
  obtain ⟨_, failed, rfl⟩ := Option.map_eq_some_iff.mp taken
  obtain ⟨actual, _, queued, _, stopped, rfl⟩ := failAppend_result failed
  cases Message.append.inj (Option.some.inj (selected.symm.trans queued))
  simpa [Cluster.update] using failed_append_keeps_shared_prefix made copied comparable stopped

/-- Writes by one leader in one term extend the same log. -/
theorem Reached.same_writer_prefix_le {rules : Rules} {run : Run} (reached : Reached rules run)
    {a b : Proposal} (first : a ∈ run.cluster.proposals) (second : b ∈ run.cluster.proposals)
    (writer : a.leader = b.leader) (term : a.entry.term = b.entry.term) (index : a.prior.length ≤ b.prior.length) :
    a.prior ++ [a.entry] <+: b.prior ++ [b.entry] :=
  reached.write_indexes.ordered a first b second writer term index

/-- A single writer cannot reuse an index in its term. Uniqueness
across different writers still needs election safety. -/
theorem Reached.writes_same_writer_term_index {rules : Rules} {run : Run} (reached : Reached rules run)
    {a b : Proposal} (first : a ∈ run.cluster.proposals) (second : b ∈ run.cluster.proposals)
    (writer : a.leader = b.leader) (term : a.entry.term = b.entry.term) (index : a.prior.length = b.prior.length) :
    a = b := by
  have covers := reached.same_writer_prefix_le first second writer term (Nat.le_of_eq index)
  have sameLog := covers.eq_of_length (by simp [index])

  -- Split the last entry off each equal prefix. This recovers both the original command and
  -- everything that preceded it.
  obtain ⟨prior, entry⟩ := List.append_inj' sameLog (by simp)
  cases a
  cases b
  simp_all

/-- Every original write follows a recorded win in the writer's term.
The log at the win is a prefix of the log before the write. -/
theorem Reached.write_has_winner {rules : Rules} {run : Run} (reached : Reached rules run)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals) :
    ∃ win ∈ run.wins, win.campaign.candidate = write.leader ∧ win.campaign.term = write.entry.term ∧
      win.entries <+: write.prior := by
  induction reached with
  | initial => simp at recorded
  | @next before after prior event taken ih =>
    have carry (member : write ∈ before.cluster.proposals) :
        ∃ win ∈ after.wins, win.campaign.candidate = write.leader ∧ win.campaign.term = write.entry.term ∧
          win.entries <+: write.prior := by
      obtain ⟨win, won, writer, term, log⟩ := ih member
      exact ⟨win, step_keeps_wins taken won, writer, term, log⟩
    rcases (step_writes taken).proposals with same | ⟨new, written⟩
    · exact carry (same ▸ recorded)
    · rw [written.added] at recorded
      rcases List.mem_cons.mp recorded with rfl | old
      · obtain ⟨voters, campaign, ballot, role⟩ := written.leader
        have active := congrArg Role.ballot role
        rw [Run.replica_ballot, Role.ballot] at active
        obtain ⟨saved, live, same⟩ := Option.map_eq_some_iff.mp active
        obtain ⟨configuration, rfl⟩ := Prod.mk.inj same
        obtain ⟨win, member, _, rfl, log⟩ := prior.live_winner write.leader live (configuration.symm ▸ ballot)
        have writer := (prior.grant_ledger.campaigns write.leader win.campaign live).1
        exact ⟨win, step_keeps_wins taken member, writer,
          (prior.ballots_at_term _ _ live).trans written.term.symm, written.prior.symm ▸ log⟩
      · exact carry old

/-- The original write used an elected ballot in the entry's term.
A later disk edit or stop cannot erase the votes behind the write. -/
theorem Reached.write_has_leader {rules : Rules} {run : Run} (reached : Reached rules run)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals) :
    ∃ voters campaign, campaign.candidate = write.leader ∧ campaign.term = write.entry.term ∧
      elected voters campaign = true ∧ GrantHistory.Supported run.cluster.grants campaign := by
  obtain ⟨win, member, writer, term, _⟩ := reached.write_has_winner recorded
  exact ⟨win.configuration, win.campaign, writer, term, reached.winning_quorum member⟩

/-- Once winners in a term agree, entries written in that term are
unique at each index. This covers writes that never made it into a reply. -/
theorem Reached.writes_unique_in_term {rules : Rules} {run : Run} (reached : Reached rules run) (term : UInt64)
    (agree : ∀ a ∈ run.wins, ∀ b ∈ run.wins, a.campaign.term = term → b.campaign.term = term →
      a.campaign.candidate = b.campaign.candidate)
    {first second : Proposal} (writtenA : first ∈ run.cluster.proposals) (writtenB : second ∈ run.cluster.proposals)
    (termA : first.entry.term = term) (termB : second.entry.term = term)
    (index : first.prior.length = second.prior.length) : first = second := by
  obtain ⟨a, wonA, writerA, atA, _⟩ := reached.write_has_winner writtenA
  obtain ⟨b, wonB, writerB, atB, _⟩ := reached.write_has_winner writtenB
  have writer := writerA.symm.trans ((agree a wonA b wonB (atA.trans termA) (atB.trans termB)).trans writerB)
  exact reached.writes_same_writer_term_index writtenA writtenB writer (termA.trans termB.symm) index

end QuorumKit.Raft.History.Changing
