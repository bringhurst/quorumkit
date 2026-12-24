import QuorumKit.Raft.History.Membership.ChangingVoters.Writes

/-!
# Find the majority that wrote each committed prefix
-/

namespace QuorumKit.Raft.History.Changing

private theorem Reached.recorded_commit {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) :
    ∃ before after, Reached rules before ∧ Continues rules after run ∧
      step rules before (.commit record.leader) = some after ∧ CommitChoice rules before record ∧
      CommitAtWriter after record := by
  induction reached with
  | initial => simp at recorded
  | next prior event taken ih =>
    rcases (step_writes taken).commits record recorded with old | ⟨rfl, choice, atWriter⟩
    · obtain ⟨before, after, source, later, committed, choice, atWriter⟩ := ih old
      exact ⟨before, after, source, .next later event taken, committed, choice, atWriter⟩
    · exact ⟨_, _, prior, .here, taken, choice, atWriter⟩

/-- A live ballot still knows what its writer committed in that term. -/
theorem Reached.own_commit_in_live_campaign {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) {campaign : Campaign}
    (active : (run.cluster.nodes record.leader).campaign = some campaign)
    (term : (run.cluster.nodes record.leader).hard.term = record.term) :
    let node := run.cluster.nodes record.leader
    record.entries <+: node.entries.take node.committed := by
  obtain ⟨_, _, _, later, _, _, atWriter⟩ := reached.recorded_commit recorded
  obtain ⟨recordedTerm, _, recordedPrefix⟩ := atWriter
  exact recordedPrefix ▸ later.commit_prefix_in_campaign record.leader (recordedTerm.trans term.symm) active

/-- A configuration record, including one that survives an interrupted
local write, follows a planned change from a drained log. The commit
index here is the writer's knowledge at the write. -/
theorem Reached.configuration_write_drained {rules : Rules} {run : Run} (reached : Reached rules run)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals) {voters : Configuration}
    (decoded : (rules.decode write.entry.command).configuration = some voters) :
    ∃ before after event, Reached rules before ∧ step rules before event = some after ∧
      Continues rules after run ∧ after.cluster.proposals = write :: before.cluster.proposals ∧
      write.prior = (before.cluster.nodes write.leader).entries ∧
      write.entry.term = (before.cluster.nodes write.leader).hard.term ∧
      write.prior.length ≤ (before.cluster.nodes write.leader).committed ∧
      (before.cluster.nodes write.leader).campaign.isSome = true ∧
      ∃ change, planMembership (rules.membership (before.cluster.nodes write.leader))
        write.prior.length (write.prior.length + 1) change = some ⟨write.prior.length + 1, voters⟩ := by
  induction reached with
  | initial => simp at recorded
  | next prior event taken known =>
    rename_i before after
    cases (step_writes taken).proposals with
    | inl same =>
      -- Go back to the write that introduced this configuration. The drain rule tells us
      -- how much had committed by then.
      obtain ⟨start, saved, writing, reachedStart, took, later, added, log, term, drained, active, planned⟩ :=
        known (same ▸ recorded)
      exact ⟨start, saved, writing, reachedStart, took, .next later event taken, added, log, term, drained, active, planned⟩
    | inr made =>
      obtain ⟨added, written⟩ := made
      rw [written.added] at recorded
      rcases List.mem_cons.mp recorded with rfl | old
      · obtain ⟨change, next, planned⟩ := written.planned (by simp [decoded])
        obtain ⟨appended, expected, expectedActive, expectedVoters⟩ := Run.configurationPlan planned
        obtain ⟨current, updated, active, target, index, plan⟩ := appendMembership_has_plan _ _ _ _ _ appended
        have votersEq := Option.some.inj (decoded.symm.trans expectedVoters)
        have updatedEq := Option.some.inj (expectedActive.symm.trans target)
        have tip := (prior.disk_tip write.leader).index
        have drained := congrArg UInt64.toNat (appendMembership_drains_log _ _ _ _ _ appended)
        rw [Run.replica_hard, tip, ← written.prior] at index drained
        rw [Run.activeMembership_from_disk active, drained, index, ← updatedEq] at plan
        have expectedPlan : expected = ⟨write.prior.length + 1, voters⟩ := by
          have position := (congrArg Membership.index updatedEq).trans index
          cases expected with
          | mk offset configuration =>
            change offset = write.prior.length + 1 at position
            change voters = configuration at votersEq
            rw [position, ← votersEq]

        obtain ⟨_, campaign, live, _⟩ := written.campaign
        refine ⟨before, after, event, prior, taken, .here, written.added, written.prior, written.term, ?_,
          Option.isSome_iff_exists.mpr ⟨campaign, live⟩, change, expectedPlan ▸ plan⟩
        rw [← drained, UInt64.toNat_ofNat']
        exact Nat.mod_le _ _
      · obtain ⟨start, saved, writing, reachedStart, took, later, added, log, term, drained, active, planned⟩ := known old
        exact ⟨start, saved, writing, reachedStart, took, .next later event taken, added, log, term, drained, active, planned⟩

/-- The source commit covers the drained log. A commit by the same
writer in the same term must be exactly that log. -/
structure DrainingCommit (write : Proposal) (record : CommitRecord) : Prop where
  term : record.term ≤ write.entry.term
  covers : write.prior <+: record.entries
  same_writer_term : record.leader = write.leader → record.term = write.entry.term → record.entries = write.prior

/-- A configuration with a nonempty prior log follows a leader commit
of that log. The replica that made the change may have learned the
commit from an append before it ran for election. -/
theorem Reached.configuration_write_after_commit {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) {write : Proposal} (recorded : write ∈ run.cluster.proposals)
    {voters : Configuration} (decoded : (rules.decode write.entry.command).configuration = some voters)
    (positive : 0 < write.prior.length) :
    ∃ before after event record, Reached rules before ∧ step rules before event = some after ∧
      Continues rules after run ∧ after.cluster.proposals = write :: before.cluster.proposals ∧
      record ∈ before.cluster.commits ∧ DrainingCommit write record := by
  obtain ⟨before, after, event, prior, taken, later, added, log, term, drained, active, _⟩ :=
    reached.configuration_write_drained recorded decoded
  have path := (Continues.next .here event taken).trans later
  obtain ⟨record, member, commitTerm, fits, covered⟩ := prior.learned_commit_term (unique.of_subset path.keeps_proposals)
    write.leader (Nat.lt_of_lt_of_le positive drained)
  rw [← log] at covered
  have available := covered.length_le
  rw [List.length_take_of_le fits] at available
  have same := Nat.le_antisymm available drained
  have committed := List.prefix_iff_eq_take.mp covered
  rw [List.length_take_of_le fits, same, List.take_length] at committed
  have includes : write.prior <+: record.entries := committed ▸ List.take_prefix _ _
  refine ⟨before, after, event, record, prior, taken, later, added, member, term.symm ▸ commitTerm, includes, ?_⟩
  intro writer sameTerm
  obtain ⟨campaign, live⟩ := Option.isSome_iff_exists.mp active
  have owns := prior.own_commit_in_live_campaign member (campaign := campaign) (writer.symm ▸ live)
    (writer.symm ▸ term.symm.trans sameTerm.symm)
  have priorLog : (before.cluster.nodes record.leader).entries.take (before.cluster.nodes record.leader).committed =
      write.prior := by
    rw [writer, ← log]
    exact List.take_of_length_le drained
  have covers : record.entries <+: write.prior := priorLog ▸ owns
  exact covers.eq_of_length (Nat.le_antisymm covers.length_le includes.length_le)

/-- Voters recovered from a full log are either the initial voters or
from a configuration write. The prefix before the write is empty or
was covered by a commit before the write could start. -/
def VotersFromCommit (rules : Rules) (run : Run) (entries : List Entry) (membership : Membership) : Prop :=
  membership = rules.base ∨
    ∃ write ∈ run.cluster.proposals,
      membership.index = write.prior.length + 1 ∧
      (rules.decode write.entry.command).configuration = some membership.configuration ∧
      write.prior ++ [write.entry] <+: entries ∧
      (∃ change, planMembership (rules.membership { entries := write.prior })
        write.prior.length (write.prior.length + 1) change = some membership) ∧
      (write.prior = [] ∨ ∃ record ∈ run.cluster.commits, DrainingCommit write record)

private theorem VotersFromCommit.take {rules : Rules} {run : Run} {entries : List Entry} {membership : Membership}
    (origin : VotersFromCommit rules run entries membership) (keep : Nat) (inside : membership.index ≤ keep) :
    VotersFromCommit rules run (entries.take keep) membership := by
  rcases origin with initial | ⟨write, member, index, decoded, copied, planned, prior⟩
  · exact Or.inl initial
  refine Or.inr ⟨write, member, index, decoded, ?_, planned, prior⟩
  apply List.prefix_of_prefix_length_le copied (List.take_prefix keep entries)
  have length := copied.length_le
  simp only [List.length_take, List.length_append, List.length_singleton] at length ⊢
  omega

theorem VotersFromCommit.carry {rules : Rules} {before after : Run} {entries : List Entry} {membership : Membership}
    (origin : VotersFromCommit rules before entries membership) (path : Continues rules before after) :
    VotersFromCommit rules after entries membership := by
  rcases origin with initial | ⟨write, member, index, decoded, copied, planned, prior⟩
  · exact Or.inl initial
  refine Or.inr ⟨write, path.keeps_proposals member, index, decoded, copied, planned, ?_⟩
  rcases prior with empty | ⟨record, committed, drained⟩
  · exact Or.inl empty
  · exact Or.inr ⟨record, path.keeps_commits committed, drained⟩

/-- Trace the latest voters on disk to their write and its prior log.
This works for a replica that stopped before it learned any commits. -/
theorem Reached.disk_voters_from_commit {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) (peer : Peer) :
    VotersFromCommit rules run (run.cluster.nodes peer).entries (rules.membership (run.cluster.nodes peer)) := by
  let node := run.cluster.nodes peer
  cases scanned : MembershipLog.latest rules.base.index (rules.slots node) with
  | none => exact Or.inl (by simp [Rules.membership, MembershipLog.recover, node, scanned])
  | some membership =>
    have recovered : rules.membership node = membership := by simp [Rules.membership, MembershipLog.recover, scanned]
    obtain ⟨offset, index, slot⟩ := MembershipLog.latest_at_slot scanned
    simp only [Rules.slots, List.getElem?_map, Option.map_eq_some_iff] at slot
    obtain ⟨entry, present, decoded⟩ := slot
    obtain ⟨write, recorded, position, payload, prefixEq⟩ := (reached.prefix_origins unique).disk peer offset entry present
    change (rules.decode entry.command).configuration = some membership.configuration at decoded
    have configuration : (rules.decode write.entry.command).configuration = some membership.configuration := payload.symm ▸ decoded
    have offsetEq : membership.index = write.prior.length + 1 := by simpa [Rules.base, position] using index
    have same : (⟨write.prior.length + 1, membership.configuration⟩ : Membership) = membership := by
      cases membership
      simp_all
    obtain ⟨before, _, _, _, _, _, _, original, _, _, _, change, planned⟩ :=
      reached.configuration_write_drained recorded configuration
    rw [same] at planned
    have plan : planMembership (rules.membership { entries := write.prior })
        write.prior.length (write.prior.length + 1) change = some membership := by
      simpa only [Rules.membership, Rules.slots, original] using planned
    rw [show rules.membership (run.cluster.nodes peer) = membership from recovered]
    refine Or.inr ⟨write, recorded, offsetEq, configuration, prefixEq ▸ List.take_prefix _ _, ⟨change, plan⟩, ?_⟩
    by_cases empty : write.prior = []
    · exact Or.inl empty
    have positive : 0 < write.prior.length := List.length_pos_iff.mpr empty
    obtain ⟨_, _, event, record, _, taken, later, _, committed, drained⟩ :=
      reached.configuration_write_after_commit unique recorded configuration positive
    exact Or.inr ⟨record, ((Continues.next .here event taken).trans later).keeps_commits committed, drained⟩

/-- A configuration beyond the cut needs a majority side from the cut
if its drained log fits there. Such a write is the next change. -/
theorem VotersFromCommit.has_side_at_drained_cut {rules : Rules} {run : Run} {node : Node} {cut : List Entry}
    (origin : VotersFromCommit rules run node.entries (rules.membership node)) (shared : cut <+: node.entries)
    (covers : ∀ write ∈ run.cluster.proposals, (rules.membership node).index = write.prior.length + 1 →
      write.prior ++ [write.entry] <+: node.entries → cut.length ≤ write.prior.length →
      ∀ record ∈ run.cluster.commits, DrainingCommit write record → write.prior <+: cut) :
    (rules.membership node).configuration.HasSide (rules.membership { entries := cut }).configuration.transitionSide := by
  by_cases inside : (rules.membership node).index ≤ cut.length
  · have same : rules.membership { entries := cut } = rules.membership node := by
      have take := MembershipLog.recover_take (snapshot := rules.base) (log := rules.slots node)
        (keep := cut.length) (by simpa [Rules.slots] using shared.length_le)
        (by simpa [Rules.membership, Rules.base] using inside)
      simpa [Rules.membership, Rules.slots, ← List.map_take, (List.prefix_iff_eq_take.mp shared).symm] using take
    rw [same]
    exact Configuration.has_transition_side _
  rcases origin with initial | ⟨write, member, index, _, copied, ⟨change, planned⟩, prior⟩
  · exact (inside (by simp [initial, Rules.base])).elim
  have priorShared : write.prior <+: cut := by
    rcases prior with empty | ⟨record, committed, drained⟩
    · simp [empty]
    · exact covers write member index copied (by omega) record committed drained
  have lengths := priorShared.length_le
  have sameLength : write.prior.length = cut.length := by omega
  rw [← priorShared.eq_of_length sameLength]
  exact planMembership_keeps_transition_side _ _ _ _ change planned

/-- If a disk includes a prefix covering the commits through its latest
configuration term, its voters need one side from that prefix. -/
theorem VotersFromCommit.has_side_after {rules : Rules} {run : Run} {node : Node} {cut : List Entry}
    (origin : VotersFromCommit rules run node.entries (rules.membership node)) (shared : cut <+: node.entries)
    (covers : ∀ entry ∈ node.entries, ∀ record ∈ run.cluster.commits, record.term ≤ entry.term → record.entries <+: cut) :
    (rules.membership node).configuration.HasSide (rules.membership { entries := cut }).configuration.transitionSide :=
  origin.has_side_at_drained_cut shared fun write _ _ copied _ record committed drained =>
    drained.covers.trans (covers write.entry (copied.subset (by simp)) record committed drained.term)

theorem exists_longest_common_prefix (a b : List Entry) :
    ∃ cut, cut <+: a ∧ cut <+: b ∧ ∀ shared, shared <+: a → shared <+: b → shared <+: cut := by
  induction a generalizing b with
  | nil => exact ⟨[], List.nil_prefix, List.nil_prefix, fun _ left _ => left⟩
  | cons first a ih =>
    cases b with
    | nil => exact ⟨[], List.nil_prefix, List.nil_prefix, fun _ _ right => right⟩
    | cons second b =>
      by_cases same : first = second
      · subst second
        obtain ⟨cut, left, right, maximal⟩ := ih b
        refine ⟨first :: cut, List.cons_prefix_cons.mpr ⟨rfl, left⟩, List.cons_prefix_cons.mpr ⟨rfl, right⟩, ?_⟩
        intro shared aHas bHas
        cases shared with
        | nil => exact List.nil_prefix
        | cons head tail =>
          obtain ⟨rfl, aTail⟩ := List.cons_prefix_cons.mp aHas
          exact List.cons_prefix_cons.mpr ⟨rfl, maximal tail aTail (List.cons_prefix_cons.mp bHas).2⟩
      · refine ⟨[], List.nil_prefix, List.nil_prefix, ?_⟩
        intro shared aHas bHas
        cases shared with
        | nil => exact List.nil_prefix
        | cons head tail =>
          have left := (List.cons_prefix_cons.mp aHas).1
          have right := (List.cons_prefix_cons.mp bHas).1
          exact (same (left.symm.trans right)).elim

/-- If each configuration beyond the common prefix was written after
draining a log that the other replica also has, the two quorums need
a majority of the same side. The origins may use different histories. -/
theorem VotersFromCommit.common_side {rules : Rules} {a b : Run} {left right : Node}
    (leftOrigin : VotersFromCommit rules a left.entries (rules.membership left))
    (rightOrigin : VotersFromCommit rules b right.entries (rules.membership right))
    (leftDrain : ∀ write ∈ a.cluster.proposals, (rules.membership left).index = write.prior.length + 1 →
      write.prior ++ [write.entry] <+: left.entries → ¬ write.prior ++ [write.entry] <+: right.entries →
      ∀ record ∈ a.cluster.commits, DrainingCommit write record → write.prior <+: right.entries)
    (rightDrain : ∀ write ∈ b.cluster.proposals, (rules.membership right).index = write.prior.length + 1 →
      write.prior ++ [write.entry] <+: right.entries → ¬ write.prior ++ [write.entry] <+: left.entries →
      ∀ record ∈ b.cluster.commits, DrainingCommit write record → write.prior <+: left.entries) :
    ∃ side, (rules.membership left).configuration.HasSide side ∧ (rules.membership right).configuration.HasSide side := by
  -- Take the longest shared prefix. A configuration write beyond the cut cannot be present
  -- in both logs, since it would extend that prefix.
  obtain ⟨cut, leftHas, rightHas, maximal⟩ := exists_longest_common_prefix left.entries right.entries
  have outside {write : Proposal} (past : cut.length ≤ write.prior.length)
      (aHas : write.prior ++ [write.entry] <+: left.entries)
      (bHas : write.prior ++ [write.entry] <+: right.entries) : False := by
    have length := (maximal _ aHas bHas).length_le
    simp only [List.length_append, List.length_singleton] at length
    omega

  refine ⟨(rules.membership { entries := cut }).configuration.transitionSide, ?_, ?_⟩
  · refine leftOrigin.has_side_at_drained_cut leftHas fun write member index copied past record committed drained => ?_
    exact maximal write.prior ((List.prefix_append _ _).trans copied)
      (leftDrain write member index copied (fun other => outside past copied other) record committed drained)
  · refine rightOrigin.has_side_at_drained_cut rightHas fun write member index copied past record committed drained => ?_
    exact maximal write.prior (rightDrain write member index copied (fun other => outside past other copied) record committed drained)
      ((List.prefix_append _ _).trans copied)

/-- Find the step that added a recorded commit, the current-term entry
it chose, and the quorum of scores under the voters on that leader's disk. -/
theorem Reached.commit_has_quorum {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) :
    ∃ before after, Reached rules before ∧ Continues rules after run ∧
      step rules before (.commit record.leader) = some after ∧ CommitChoice rules before record := by
  obtain ⟨before, after, source, later, committed, choice, _⟩ := reached.recorded_commit recorded
  exact ⟨before, after, source, later, committed, choice⟩

/-- A commit ends at a current-term entry written by that leader.
Find the original local write for the chosen prefix. -/
theorem CommitChoice.original_write {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) :
    ∃ write ∈ before.cluster.proposals, write.leader = record.leader ∧ write.entry.term = record.term ∧
      write.prior ++ [write.entry] = record.entries := by
  obtain ⟨campaign, active, _⟩ := choice.election
  obtain ⟨entry, present, term⟩ := choice.currentEntry
  obtain ⟨write, member, writer, offset, original⟩ :=
    reached.live_term_entry_is_local record.leader active present (term.trans choice.term.symm)
  have writeTerm := (congrArg Entry.term original).trans term
  have current : (before.cluster.nodes write.leader).campaign.isSome = true := by simp [writer, active]
  have kept := reached.write_prefix_at_live_campaign member (by rw [writer, choice.term, writeTerm]) current
  have positive := Nat.lt_of_le_of_lt (Nat.zero_le _) choice.advanced
  have length : (write.prior ++ [write.entry]).length = record.index := by
    simp only [List.length_append, List.length_singleton, offset]
    omega
  refine ⟨write, member, writer, writeTerm, ?_⟩
  exact (List.prefix_iff_eq_take.mp kept).trans (by rw [length, writer, ← choice.chosen])

theorem CommitChoice.entries_in_term {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) :
    ∀ entry ∈ record.entries, entry.term ≤ record.term := by
  intro entry present
  rw [choice.chosen] at present
  have member := (List.take_prefix record.index (before.cluster.nodes record.leader).entries).subset present
  exact choice.term ▸ (reached.disk_terms record.leader).past entry member

/-- A commit extends the starting log of the campaign that made it. -/
theorem CommitChoice.writer_win {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) :
    ∃ win ∈ before.wins, win.campaign.candidate = record.leader ∧ win.campaign.term = record.term ∧
      win.entries <+: record.entries := by
  obtain ⟨write, original, writer, term, chosen⟩ := choice.original_write reached
  obtain ⟨win, won, leader, round, log⟩ := reached.write_has_winner original
  exact ⟨win, won, leader.trans writer, round.trans term, chosen ▸ log.trans (List.prefix_append _ _)⟩

/-- An earlier commit by this writer in this term ends before the new
choice. The live ballot still knows the earlier prefix. -/
theorem CommitChoice.after_own_commit {rules : Rules} {before : Run} {record prior : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) (member : prior ∈ before.cluster.commits)
    (writer : prior.leader = record.leader) (term : prior.term = record.term) :
    prior.entries <+: record.entries ∧ prior.entries.length < record.entries.length := by
  let node := before.cluster.nodes record.leader
  obtain ⟨campaign, active, _⟩ := choice.election
  have owned : prior.entries <+: node.entries.take node.committed := by
    simpa only [writer, node] using reached.own_commit_in_live_campaign member (campaign := campaign)
      (writer.symm ▸ active) (writer.symm ▸ choice.term.trans term.symm)
  obtain ⟨entry, indexed, _⟩ := choice.currentEntry
  have atEnd := (List.getElem?_eq_some_iff.mp indexed).1
  have advanced : node.committed < record.index := choice.advanced
  have fits : record.index ≤ node.entries.length := by
    change record.index - 1 < node.entries.length at atEnd
    omega
  have shorter : prior.entries.length < record.entries.length := by
    have bound := owned.length_le
    rw [choice.chosen, List.length_take_of_le fits]
    rw [List.length_take] at bound
    exact Nat.lt_of_le_of_lt (Nat.le_trans bound (Nat.min_le_left _ _)) advanced
  exact ⟨List.prefix_of_prefix_length_le (owned.trans (List.take_prefix _ _))
    (choice.chosen.symm ▸ List.take_prefix _ _) (Nat.le_of_lt shorter), shorter⟩

/-- A write by this commit's leader in its term is comparable with the
chosen prefix, even if it occurred after the choice. -/
theorem CommitChoice.compare_own_write {rules : Rules} {before last : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) (path : Continues rules before last)
    {write : Proposal} (member : write ∈ last.cluster.proposals) (writer : write.leader = record.leader)
    (term : write.entry.term = record.term) :
    write.prior ++ [write.entry] <+: record.entries ∨ record.entries <+: write.prior ++ [write.entry] := by
  obtain ⟨chosenWrite, original, owner, round, chosen⟩ := choice.original_write reached
  have final := path.reached reached
  have stored := path.keeps_proposals original
  rcases Nat.le_total write.prior.length chosenWrite.prior.length with shorter | longer
  · exact Or.inl (chosen ▸ final.same_writer_prefix_le member stored (writer.trans owner.symm) (term.trans round.symm) shorter)
  · exact Or.inr (chosen ▸ final.same_writer_prefix_le stored member (owner.trans writer.symm) (round.trans term.symm) longer)

-- A configuration beyond the chosen index would be in the same term.
-- Its writer already committed through that index to drain its log.
private theorem CommitChoice.membership_within {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) :
    (rules.membership (before.cluster.nodes record.leader)).index ≤ record.index := by
  let node := before.cluster.nodes record.leader

  -- Read the term at the end of the chosen prefix. This is where the current-term
  -- restriction enters the argument.
  obtain ⟨entry, atEnd, endTerm⟩ := choice.currentEntry
  have existsEnd := (List.getElem?_eq_some_iff.mp atEnd).1
  have advances := choice.advanced
  change node.committed < record.index at advances
  change record.index - 1 < node.entries.length at existsEnd
  show (rules.membership node).index ≤ record.index
  cases scanned : MembershipLog.latest rules.base.index (rules.slots node) with
  | none =>
    unfold Rules.membership MembershipLog.recover
    rw [scanned]
    simp [Rules.base]
  | some membership =>
    have recovered : rules.membership node = membership := by simp [Rules.membership, MembershipLog.recover, scanned]
    obtain ⟨offset, index, slot⟩ := MembershipLog.latest_at_slot scanned
    simp only [Rules.slots, List.getElem?_map, Option.map_eq_some_iff] at slot
    obtain ⟨configuration, present, decoded⟩ := slot
    have position : membership.index = offset + 1 := by simpa [Rules.base] using index
    rw [recovered]
    by_cases kept : membership.index ≤ record.index
    · exact kept
    exfalso
    have higher : record.index - 1 < offset := by omega
    have terms := reached.disk_terms record.leader
    have lower := terms.term_le_of_before higher atEnd present
    have upper := terms.past configuration (List.mem_of_getElem? present)
    have term : configuration.term = node.hard.term := UInt64.le_antisymm upper (choice.term.trans endTerm.symm ▸ lower)
    obtain ⟨campaign, active, _⟩ := choice.election
    obtain ⟨write, member, writer, location, payload⟩ :=
      reached.live_term_entry_is_local record.leader active present term
    have voterRecord : (rules.decode write.entry.command).configuration = some membership.configuration :=
      payload.symm ▸ decoded
    obtain ⟨start, _, event, _, taken, later, _, _, writtenTerm, drained, _, _⟩ :=
      reached.configuration_write_drained member voterRecord
    have run := (Continues.next .here event taken).trans later
    have priorTerm : (start.cluster.nodes record.leader).hard.term = node.hard.term := by
      rw [← writer, ← writtenTerm, payload, term]
    have committed := run.commit_index_in_campaign record.leader priorTerm (by simp [active])
    rw [writer, location] at drained
    change (start.cluster.nodes record.leader).committed ≤ node.committed at committed
    omega

/-- The log through a commit has the voters that authorized it. -/
theorem CommitChoice.voters_in_prefix {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) :
    rules.membership { entries := record.entries } = rules.membership (before.cluster.nodes record.leader) := by
  let node := before.cluster.nodes record.leader
  obtain ⟨entry, atEnd, _⟩ := choice.currentEntry
  have existsEnd := (List.getElem?_eq_some_iff.mp atEnd).1
  have advances := choice.advanced
  change node.committed < record.index at advances
  change record.index - 1 < node.entries.length at existsEnd
  have fits : record.index ≤ node.entries.length := by omega
  have inside := choice.membership_within reached
  have same := MembershipLog.recover_take (snapshot := rules.base) (log := rules.slots node) (keep := record.index)
    (by simpa [Rules.slots] using fits) (by simpa [Rules.membership, Rules.base, node] using inside)
  simpa [choice.chosen, Rules.membership, Rules.slots, List.map_take] using same

/-- Trace the authorizing voters to a configuration write in the chosen
prefix. The commit that let the writer drain its prior log was already
recorded before this choice. -/
theorem CommitChoice.voters_from_commit {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (unique : UniqueWrites before.cluster.proposals) :
    VotersFromCommit rules before record.entries (rules.membership { entries := record.entries }) := by
  have origin := reached.disk_voters_from_commit unique record.leader
  rw [choice.voters_in_prefix reached, choice.chosen]
  exact origin.take record.index (choice.membership_within reached)

/-- A common prefix that has the prior commits through this choice
selects a side that the commit quorum must cover. -/
theorem CommitChoice.side_after_prior_commits {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (unique : UniqueWrites before.cluster.proposals) {cut : List Entry} (shared : cut <+: record.entries)
    (covers : ∀ prior ∈ before.cluster.commits, prior.entries <+: cut) :
    (rules.membership { entries := record.entries }).configuration.HasSide
      (rules.membership { entries := cut }).configuration.transitionSide :=
  (choice.voters_from_commit reached unique).has_side_after (node := { entries := record.entries }) shared
    (fun _ _ prior member _ => covers prior member)

theorem CommitChoice.prefix_quorum {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) :
    replicated (rules.membership { entries := record.entries }).configuration
      ((before.cluster.nodes record.leader).commitMatches record.leader) record.index = true := by
  rw [choice.voters_in_prefix reached]
  exact choice.quorum

/-- A commit voter had the chosen prefix on disk in the leader's term
at or before the commit choice. Each voter can have a different witness. -/
def CommitCopy (rules : Rules) (before : Run) (record : CommitRecord) (voter : Peer) : Prop :=
  ∃ disk, Reached rules disk ∧ Continues rules disk before ∧
    (disk.cluster.nodes voter).hard.term = record.term ∧ record.entries <+: (disk.cluster.nodes voter).entries

theorem CommitChoice.durable_match {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (unique : UniqueWrites before.cluster.proposals) (voter : Peer)
    (matched : record.index ≤ (before.cluster.nodes record.leader).commitMatches record.leader voter) :
    CommitCopy rules before record voter := by
  by_cases self : voter = record.leader
  · subst voter
    refine ⟨before, reached, .here, choice.term, ?_⟩
    rw [choice.chosen]
    exact List.take_prefix _ _
  · have score := matched
    simp only [Node.commitMatches, self, ite_false] at score
    have positive := Nat.lt_of_le_of_lt (Nat.zero_le _) choice.advanced

    -- The majority that elected the writer can differ from the one that committed the
    -- entry. Keep track of the campaign that started the write.
    obtain ⟨campaign, active, _⟩ := choice.election
    obtain ⟨disk, saved, earlier, term, covered⟩ :=
      reached.match_score_has_prefix unique record.leader voter active (Nat.lt_of_lt_of_le positive score)
    refine ⟨disk, saved, earlier, term.trans choice.term, ?_⟩
    rw [choice.chosen]
    exact (List.take_prefix_take_left score).trans covered

/-- When each term and offset names one original write, every recorded
commit has a quorum that wrote the same prefix. The configuration is
from the leader's disk at the commit step, not its election. -/
theorem Reached.commit_prefix_has_quorum {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) {record : CommitRecord} (recorded : record ∈ run.cluster.commits) :
    ∃ before after, Reached rules before ∧ Continues rules after run ∧
      step rules before (.commit record.leader) = some after ∧ CommitChoice rules before record ∧
      ∀ voter, record.index ≤ (before.cluster.nodes record.leader).commitMatches record.leader voter →
        CommitCopy rules before record voter := by
  obtain ⟨before, after, prior, later, taken, choice⟩ := reached.commit_has_quorum recorded
  have path := (Continues.next .here (.commit record.leader) taken).trans later
  exact ⟨before, after, prior, later, taken, choice,
    choice.durable_match prior (unique.of_subset path.keeps_proposals)⟩

private theorem Continues.grant_added {rules : Rules} {earlier last : Run} {grant : Grant}
    (path : Continues rules earlier last) (absent : grant ∉ earlier.cluster.grants)
    (recorded : grant ∈ last.cluster.grants) :
    ∃ voting voted event, Continues rules earlier voting ∧
      step rules voting event = some voted ∧ Continues rules voted last ∧
      grant ∉ voting.cluster.grants ∧ grant ∈ voted.cluster.grants := by
  induction path with
  | here => exact (absent recorded).elim
  | next prior event taken known =>
    rename_i before after
    by_cases old : grant ∈ before.cluster.grants
    · obtain ⟨voting, voted, event, arrived, cast, later, missing, present⟩ := known old
      exact ⟨voting, voted, event, arrived, cast, .next later _ taken, missing, present⟩
    · exact ⟨before, after, event, prior, taken, .here, old, recorded⟩

/-- If the commit and a later-term election require a majority of the
same list, a shared voter wrote the committed prefix before voting. -/
theorem CommitChoice.shared_voter {rules : Rules} {before last : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (unique : UniqueWrites before.cluster.proposals) (path : Continues rules before last)
    {win : Win} (won : win ∈ last.wins) (laterTerm : record.term < win.campaign.term)
    {side : List Peer} (commitSide : (rules.membership (before.cluster.nodes record.leader)).configuration.HasSide side)
    (electionSide : win.configuration.HasSide side) :
    ∃ voter ∈ side, voter ∈ win.campaign.votes ∧
      ∃ disk voting voted event, Reached rules disk ∧ Continues rules disk before ∧
        (disk.cluster.nodes voter).hard.term = record.term ∧ record.entries <+: (disk.cluster.nodes voter).entries ∧
        Continues rules disk voting ∧ step rules voting event = some voted ∧ Continues rules voted last ∧
        (⟨voter, win.campaign.term, win.campaign.candidate⟩ : Grant) ∉ voting.cluster.grants ∧
        (⟨voter, win.campaign.term, win.campaign.candidate⟩ : Grant) ∈ voted.cluster.grants := by
  obtain ⟨electedHere, supported⟩ := (path.reached reached).winning_quorum won
  obtain ⟨voter, member, matched, counted⟩ :=
    quorums_intersect_on _ _ side _ _ commitSide electionSide choice.quorum electedHere
  have voted := List.contains_iff_mem.mp counted
  obtain ⟨disk, saved, earlier, diskTerm, log⟩ := choice.durable_match reached unique voter (of_decide_eq_true matched)
  let grant : Grant := ⟨voter, win.campaign.term, win.campaign.candidate⟩
  have absent : grant ∉ disk.cluster.grants := by
    intro granted
    have held := saved.grant_ledger.durable grant granted
    rcases held with past | ⟨same, _⟩
    · exact (UInt64.lt_asymm laterTerm (diskTerm ▸ past)).elim
    · exact (UInt64.ne_of_lt laterTerm (same.trans diskTerm).symm).elim
  obtain ⟨voting, granted, event, arrived, cast, later, missing, present⟩ :=
    (earlier.trans path).grant_added absent (supported voter voted)
  exact ⟨voter, member, voted, disk, voting, granted, event, saved, earlier, diskTerm, log,
    arrived, cast, later, missing, present⟩

/-- The request can be made from a log comparable to the prefix. Either
that log includes the prefix or it ends earlier along the same prefix. -/
def AppendFitsPrefix (append : Append) (entries : List Entry) : Prop :=
  ∃ sender : Node, (∃ prev count, sender.makeAppend append.sender append.recipient prev count = some append) ∧
    (entries <+: sender.entries ∨ sender.entries <+: entries)

/-- A disk keeps a prefix while appends that can change it come from
compatible logs. Old requests and requests newer than the final disk
term cannot change that disk along this part of the history. -/
theorem Continues.keeps_voter_prefix {rules : Rules} {written last : Run}
    (path : Continues rules written last) (reached : Reached rules written) (voter : Peer) {entries : List Entry}
    (copied : entries <+: (written.cluster.nodes voter).entries)
    (compatible : ∀ atDisk, Reached rules atDisk → Continues rules atDisk last → ∀ append,
      Message.append append ∈ atDisk.cluster.network → append.recipient = voter →
      (written.cluster.nodes voter).hard.term ≤ append.term → append.term ≤ (last.cluster.nodes voter).hard.term →
      AppendFitsPrefix append entries) :
    entries <+: (last.cluster.nodes voter).entries := by
  induction path with
  | here => exact copied
  | @next before after prior event taken known =>
    have next := Continues.next .here event taken
    have progress := (step_progress taken voter).term
    have kept := known fun atDisk priorDisk toBefore append queued recipient lower upper =>
      compatible atDisk priorDisk (toBefore.trans next) append queued recipient lower (UInt64.le_trans upper progress)
    cases (step_writes taken).disks with
    | same _ entries => exact entries voter ▸ kept
    | @localWrite write written =>
      by_cases writer : voter = write.leader
      · subst voter
        rw [written.written, written.prior]
        exact kept.trans (List.prefix_append _ _)
      · exact written.other voter writer ▸ kept
    | @append append _ queued other changed =>
      by_cases recipient : append.recipient = voter
      · rw [← recipient] at kept ⊢
        rcases changed.log_unchanged_or_term with same | term
        · exact same ▸ kept
        have lower := ((prior.trans next).progress voter).term
        rw [← recipient, term] at lower
        have upper : append.term ≤ (after.cluster.nodes voter).hard.term := by
          rw [← recipient, term]
          exact UInt64.le_refl _

        -- Compare the incoming batch with the prefix the voter needs for the election. A
        -- delayed packet still has a sender and a send term.
        obtain ⟨_, ⟨_, _, made⟩, comparable⟩ :=
          compatible before (prior.reached reached) next append queued recipient (recipient ▸ lower) upper
        exact changed.keeps_prefix made kept comparable
      · exact other voter (Ne.symm recipient) ▸ kept

/-- A vote does not write log records. If the prior copies survived
compatible appends, the prefix is still on disk at the vote. The vote
term caps the append terms that can affect that disk before the grant. -/
theorem Continues.keeps_prefix_until_grant {rules : Rules} {written voting voted : Run}
    (path : Continues rules written voting) (reached : Reached rules written) {event : Event}
    (cast : step rules voting event = some voted) {grant : Grant}
    (missing : grant ∉ voting.cluster.grants) (granted : grant ∈ voted.cluster.grants) {entries : List Entry}
    (copied : entries <+: (written.cluster.nodes grant.voter).entries)
    (compatible : ∀ atDisk, Reached rules atDisk → Continues rules atDisk voting →
      grant ∉ atDisk.cluster.grants → ∀ append,
      Message.append append ∈ atDisk.cluster.network → append.recipient = grant.voter →
      (written.cluster.nodes grant.voter).hard.term ≤ append.term → append.term ≤ grant.term →
      AppendFitsPrefix append entries) :
    entries <+: (voting.cluster.nodes grant.voter).entries ∧ entries <+: (voted.cluster.nodes grant.voter).entries := by
  obtain ⟨term, unchanged⟩ := vote_step_at_grant cast granted missing
  have upper := (step_progress cast grant.voter).term
  rw [term] at upper
  have kept := path.keeps_voter_prefix reached grant.voter copied (fun atDisk prior toVote append queued recipient low high =>
    compatible atDisk prior toVote (fun has => missing (toVote.grants_subset has)) append queued recipient low
      (UInt64.le_trans high upper))
  exact ⟨kept, unchanged ▸ kept⟩

/-- A shared voter still has the commit prefix when it casts the later
vote if the appends in between come from compatible logs. This checks
appends only from the commit term through the vote term and only while
that voter has yet to grant the vote. -/
theorem CommitChoice.shared_voter_keeps_prefix {rules : Rules} {before last : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (unique : UniqueWrites before.cluster.proposals) (path : Continues rules before last)
    {win : Win} (won : win ∈ last.wins) (laterTerm : record.term < win.campaign.term)
    {side : List Peer} (commitSide : (rules.membership (before.cluster.nodes record.leader)).configuration.HasSide side)
    (electionSide : win.configuration.HasSide side)
    (compatible : ∀ atDisk, Reached rules atDisk → Continues rules atDisk last → ∀ append,
      append.recipient ∈ side → append.recipient ∈ win.campaign.votes →
      (⟨append.recipient, win.campaign.term, win.campaign.candidate⟩ : Grant) ∉ atDisk.cluster.grants →
      Message.append append ∈ atDisk.cluster.network → record.term ≤ append.term → append.term ≤ win.campaign.term →
      AppendFitsPrefix append record.entries) :
    ∃ voter ∈ side, voter ∈ win.campaign.votes ∧
      ∃ voting voted event, Reached rules voting ∧ step rules voting event = some voted ∧ Continues rules voted last ∧
        (⟨voter, win.campaign.term, win.campaign.candidate⟩ : Grant) ∉ voting.cluster.grants ∧
        (⟨voter, win.campaign.term, win.campaign.candidate⟩ : Grant) ∈ voted.cluster.grants ∧
        record.entries <+: (voting.cluster.nodes voter).entries ∧ record.entries <+: (voted.cluster.nodes voter).entries := by
  obtain ⟨voter, member, counted, disk, voting, voted, event, saved, _, diskTerm, copied, arrived, cast, later, missing, granted⟩ :=
    choice.shared_voter reached unique path won laterTerm commitSide electionSide
  have toLast := (Continues.next .here event cast).trans later
  have kept := arrived.keeps_prefix_until_grant saved cast missing granted copied
    (fun atDisk prior toVote absent append queued recipient lower upper =>
      compatible atDisk prior (toVote.trans toLast) append (recipient ▸ member) (recipient ▸ counted)
        (recipient ▸ absent) queued (diskTerm ▸ lower) upper)
  exact ⟨voter, member, counted, voting, voted, event, arrived.reached saved, cast, later, missing, granted, kept⟩

end QuorumKit.Raft.History.Changing
