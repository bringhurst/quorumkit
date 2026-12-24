import QuorumKit.Raft.History.Membership.ChangingVoters.Winners

/-!
# Election safety, leader completeness and committed prefixes
-/

namespace QuorumKit.Raft.History.Changing

private theorem Reached.commit_writer_in_term {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (member : record ∈ run.cluster.commits) :
    ∃ win ∈ run.wins, win.campaign.candidate = record.leader ∧ win.campaign.term = record.term := by
  obtain ⟨before, _, atChoice, later, taken, choice⟩ := reached.commit_has_quorum member
  obtain ⟨win, won, leader, term, _⟩ := choice.writer_win atChoice
  exact ⟨win, ((Continues.next .here _ taken).trans later).wins_subset won, leader, term⟩

/-- A later win that lacks a commit still shares a majority side if it
has the preceding commits. On the winner's side, a configuration in an
intervening term would come from a win that already has the commit.
Changes in the commit term come from its writer. -/
theorem CommitChoice.common_side_for_later_win {rules : Rules} {before last : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (path : Continues rules before last) (unique : UniqueWrites last.cluster.proposals)
    {win : Win} (won : win ∈ last.wins) (missing : ¬ record.entries <+: win.entries)
    (writer : ∀ other ∈ last.wins, other.campaign.term = record.term → other.campaign.candidate = record.leader)
    (older : ∀ prior ∈ last.cluster.commits, prior.term < record.term → prior.entries <+: record.entries)
    (earlier : ∀ other ∈ last.wins, record.term < other.campaign.term → other.campaign.term < win.campaign.term →
      record.entries <+: other.entries)
    (preceding : ∀ prior ∈ before.cluster.commits,
      (prior.term < record.term ∨ prior.term = record.term ∧ prior.entries.length < record.entries.length) →
      prior.entries <+: win.entries) :
    ∃ side, (rules.membership { entries := record.entries }).configuration.HasSide side ∧ win.configuration.HasSide side := by
  have final := path.reached reached
  have left := choice.voters_from_commit reached (unique.of_subset path.keeps_proposals)
  obtain ⟨voters, right⟩ := final.winner_voters_from_commit unique won
  rw [voters]
  apply left.common_side (left := { entries := record.entries }) (right := { entries := win.entries }) right
  · intro write _ _ copied _ prior member drained
    have entry : write.entry ∈ record.entries := copied.subset (by simp)
    have notLater := UInt64.le_trans drained.term (choice.entries_in_term reached write.entry entry)
    apply drained.covers.trans
    apply preceding prior member
    rcases UInt64.lt_or_eq_of_le notLater with old | same
    · exact Or.inl old
    have inHistory := path.keeps_commits member
    obtain ⟨election, elected, owner, round⟩ := final.commit_writer_in_term inHistory
    have sameWriter := owner.symm.trans (writer election elected (round.trans same))
    exact Or.inr ⟨same, (choice.after_own_commit reached member sameWriter same).2⟩
  · intro write known _ copied _ prior committed drained
    have entry : write.entry ∈ win.entries := copied.subset (by simp)
    have beforeWin := final.winner_entries_before_term won write.entry entry
    obtain ⟨election, elected, owner, round, growing⟩ := final.write_has_winner known
    by_cases newer : record.term < write.entry.term
    · have covers := earlier election elected (round.symm ▸ newer) (round.symm ▸ beforeWin)
      exact (missing (covers.trans (growing.trans ((List.prefix_append _ _).trans copied)))).elim
    have byCommit : write.entry.term ≤ record.term := UInt64.le_iff_toNat_le.mpr
      (Nat.le_of_not_gt fun greater => newer (UInt64.lt_iff_toNat_lt.mpr greater))
    rcases UInt64.lt_or_eq_of_le (UInt64.le_trans drained.term byCommit) with old | same
    · exact drained.covers.trans (older prior committed old)
    have atTerm := UInt64.le_antisymm byCommit (same ▸ drained.term)

    -- A common term gives us one writer. Its sequence of proposals tells us how the two
    -- prefixes fit together.
    have sameWriter := owner.symm.trans (writer election elected (round.trans atTerm))
    rcases choice.compare_own_write reached path known sameWriter atTerm with into | beyond
    · exact (List.prefix_append _ _).trans into
    · exact (missing (beyond.trans copied)).elim

/-- A shared majority side forces a later winner to have the commit.
Sends from the commit term come from its writer. Later sends keep the
prefix when their wins already have it. A send in the target term can
only use another win while the shared voter still owes its vote. -/
theorem CommitChoice.winner_covers_prefix_on_side {rules : Rules} {before last : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (path : Continues rules before last) (unique : UniqueWrites last.cluster.proposals)
    {win : Win} (won : win ∈ last.wins) (laterTerm : record.term < win.campaign.term)
    {side : List Peer} (commitSide : (rules.membership { entries := record.entries }).configuration.HasSide side)
    (electionSide : win.configuration.HasSide side)
    (writer : ∀ other ∈ last.wins, other.campaign.term = record.term → other.campaign.candidate = record.leader)
    (earlier : ∀ other ∈ last.wins, record.term < other.campaign.term → other.campaign.term < win.campaign.term →
      record.entries <+: other.entries)
    (alreadyWon : ∀ atDisk, Reached rules atDisk → Continues rules atDisk last → win ∉ atDisk.wins →
      ∀ other ∈ atDisk.wins, other.campaign.term = win.campaign.term → record.entries <+: other.entries) :
    record.entries <+: win.entries := by
  have final := path.reached reached
  obtain ⟨write, original, leader, term, chosen⟩ := choice.original_write reached
  have member := path.keeps_proposals original
  have compatible : ∀ atDisk, Reached rules atDisk → Continues rules atDisk last → ∀ append,
      append.recipient ∈ side → append.recipient ∈ win.campaign.votes →
      (⟨append.recipient, win.campaign.term, win.campaign.candidate⟩ : Grant) ∉ atDisk.cluster.grants →
      Message.append append ∈ atDisk.cluster.network → record.term ≤ append.term → append.term ≤ win.campaign.term →
      AppendFitsPrefix append record.entries := by
    intro disk atDisk toLast append _ counted missing queued lower upper
    obtain ⟨sent, other, sentReached, toDisk, elected, otherTerm, sender, log, made⟩ := atDisk.queued_append_follows_win queued
    have atQueue := toDisk.wins_subset elected
    have inHistory := toLast.wins_subset atQueue
    rcases UInt64.lt_or_eq_of_le lower with afterCommit | atCommit
    · refine ⟨_, made, Or.inl (List.IsPrefix.trans (?_ : record.entries <+: other.entries) log)⟩
      rcases UInt64.lt_or_eq_of_le upper with beforeWin | sameTerm
      · exact earlier other inHistory (otherTerm.symm ▸ afterCommit) (otherTerm.symm ▸ beforeWin)
      · have unavailable : win ∉ disk.wins := fun w => missing ((atDisk.winning_quorum w).2 _ counted)
        exact alreadyWon disk atDisk toLast unavailable other atQueue (otherTerm.trans sameTerm)
    · have owner : append.sender = write.leader := sender.symm.trans ((writer other inHistory (otherTerm.trans atCommit.symm)).trans leader.symm)
      obtain ⟨source, _, _, request, comparable⟩ :=
        atDisk.queued_append_compares_writer_prefix_along toLast queued member owner (atCommit.symm.trans term.symm)
      exact ⟨source.cluster.nodes append.sender, request, chosen ▸ comparable⟩

  have diskSide := choice.voters_in_prefix reached ▸ commitSide
  obtain ⟨voter, _, counted, voting, voted, event, atVote, cast, later, missing, granted, copied, _⟩ :=
    choice.shared_voter_keeps_prefix reached (unique.of_subset path.keeps_proposals) path won laterTerm
      diskSide electionSide compatible
  have compared := atVote.grant_compares_winner cast later won counted missing granted
  have matched : (voting.cluster.nodes voter).entries[write.prior.length]? = some write.entry := by
    obtain ⟨suffix, full⟩ := copied
    rw [← full, ← chosen, List.getElem?_append_left (by simp)]
    simp
  have oneWriter : ∀ other ∈ last.cluster.proposals, other.entry.term = write.entry.term → other.leader = write.leader := by
    intro other known same
    obtain ⟨election, saved, owner, electionTerm, _⟩ := final.write_has_winner known
    exact owner.symm.trans ((writer election saved (electionTerm.trans (same.trans term))).trans leader.symm)
  have intervening : ∀ other ∈ last.cluster.proposals, write.entry.term < other.entry.term →
      other.entry.term < win.campaign.term → write.prior ++ [write.entry] <+: other.prior := by
    intro other known afterCommit beforeWin
    obtain ⟨election, saved, _, electionTerm, grows⟩ := final.write_has_winner known
    have includes := earlier election saved (electionTerm.symm ▸ term ▸ afterCommit) (electionTerm.symm ▸ beforeWin)
    exact chosen.symm ▸ includes.trans grows
  exact chosen ▸ final.winner_covers_matched_write atVote unique won member compared matched oneWriter intervening

private theorem oldest_win_matching {wins : List Win} {test : Win → Prop} (existsWin : ∃ win ∈ wins, test win) :
    ∃ win ∈ wins, test win ∧ ∀ prior, prior <:+ wins → win ∉ prior → ∀ other ∈ prior, ¬test other := by
  induction wins with
  | nil => simp at existsWin
  | cons latest older ih =>
    by_cases earlier : ∃ win ∈ older, test win
    · obtain ⟨win, member, matched, first⟩ := ih earlier
      refine ⟨win, List.mem_cons_of_mem _ member, matched, ?_⟩
      intro prior suffix missing other stored
      rcases List.suffix_cons_iff.mp suffix with rfl | previous
      · exact (missing (List.mem_cons_of_mem _ member)).elim
      · exact first prior previous missing other stored
    · obtain ⟨win, member, matched⟩ := existsWin
      rcases List.mem_cons.mp member with rfl | olderWin
      · refine ⟨win, by simp, matched, ?_⟩
        intro prior suffix missing other stored found
        rcases List.suffix_cons_iff.mp suffix with rfl | previous
        · exact missing (by simp)
        · exact earlier ⟨other, previous.subset stored, found⟩
      · exact (earlier ⟨win, olderWin, matched⟩).elim

/-- Choose the oldest win in the target term that lacks the commit.
Every win already recorded when its shared voter grants has the prefix
if it came from the target term. The commit can be recorded after the
oldest such win. The shared voter still wrote the prefix before voting. -/
theorem CommitChoice.term_covers_prefix_on_sides {rules : Rules} {before last : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (path : Continues rules before last) (unique : UniqueWrites last.cluster.proposals)
    {term : UInt64} (laterTerm : record.term < term)
    (writer : ∀ other ∈ last.wins, other.campaign.term = record.term → other.campaign.candidate = record.leader)
    (earlier : ∀ other ∈ last.wins, record.term < other.campaign.term → other.campaign.term < term →
      record.entries <+: other.entries)
    (shared : ∀ other ∈ last.wins, other.campaign.term = term → ¬ record.entries <+: other.entries →
      ∃ side, (rules.membership { entries := record.entries }).configuration.HasSide side ∧ other.configuration.HasSide side) :
    ∀ win ∈ last.wins, win.campaign.term = term → record.entries <+: win.entries := by
  intro win won round
  by_cases covered : record.entries <+: win.entries
  · exact covered
  obtain ⟨first, recorded, ⟨atTerm, missing⟩, oldest⟩ := oldest_win_matching
    (test := fun w => w.campaign.term = term ∧ ¬ record.entries <+: w.entries) ⟨win, won, round, covered⟩
  obtain ⟨side, commitSide, electionSide⟩ := shared first recorded atTerm missing
  have prior : ∀ current ∈ last.wins, record.term < current.campaign.term →
      current.campaign.term < first.campaign.term → record.entries <+: current.entries := by
    simpa only [atTerm] using earlier
  have contains := choice.winner_covers_prefix_on_side reached path unique recorded (atTerm ▸ laterTerm)
    commitSide electionSide writer prior (fun atDisk _ history absent other member same => by
      by_cases has : record.entries <+: other.entries
      · exact has
      · exact (oldest atDisk.wins history.wins_suffix absent other member ⟨same.trans atTerm, has⟩).elim)
  exact (missing contains).elim

/-- Two winners in one term must name the same candidate if their logs
start with the same prefix covering the commits from earlier terms. -/
theorem Reached.same_candidate_after_shared_commits {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) {a b : Win} (first : a ∈ run.wins) (second : b ∈ run.wins)
    (term : a.campaign.term = b.campaign.term) {cut : List Entry} (sharedA : cut <+: a.entries) (sharedB : cut <+: b.entries)
    (covers : ∀ record ∈ run.cluster.commits, record.term < a.campaign.term → record.entries <+: cut) :
    a.campaign.candidate = b.campaign.candidate := by
  -- Start with the lists the two winners used. To count an intersection we need to know
  -- which committed configurations led to those lists.
  obtain ⟨votersA, fromA⟩ := reached.winner_voters_from_commit unique first
  obtain ⟨votersB, fromB⟩ := reached.winner_voters_from_commit unique second
  apply reached.same_candidate_on_side first second
    (voters := (rules.membership { entries := cut }).configuration.transitionSide) _ _ term
  · rw [votersA]
    exact fromA.has_side_after (node := { entries := a.entries }) sharedA
      (fun entry member record committed older =>
        covers record committed (UInt64.lt_of_le_of_lt older (reached.winner_entries_before_term first entry member)))
  · rw [votersB]
    exact fromB.has_side_after (node := { entries := b.entries }) sharedB
      (fun entry member record committed older =>
        covers record committed (term.symm ▸ UInt64.lt_of_le_of_lt older (reached.winner_entries_before_term second entry member)))

/-- Two winners in one term agree once each has the earlier commits.
Their logs can end at different indices or contain different suffixes. -/
theorem Reached.same_candidate_with_earlier_commits {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) {a b : Win} (first : a ∈ run.wins) (second : b ∈ run.wins)
    (term : a.campaign.term = b.campaign.term)
    (coversA : ∀ record ∈ run.cluster.commits, record.term < a.campaign.term → record.entries <+: a.entries)
    (coversB : ∀ record ∈ run.cluster.commits, record.term < b.campaign.term → record.entries <+: b.entries) :
    a.campaign.candidate = b.campaign.candidate := by
  obtain ⟨_, left, right, maximal⟩ := exists_longest_common_prefix a.entries b.entries
  exact reached.same_candidate_after_shared_commits unique first second term left right
    (fun record committed older => maximal _ (coversA record committed older) (coversB record committed (term ▸ older)))

private theorem exists_minimal_key {α : Type} (key : α → Nat) (test : α → Prop) (witness : ∃ x, test x) :
    ∃ x, test x ∧ ∀ y, key y < key x → ¬test y := by
  obtain ⟨first, found⟩ := witness
  suffices minimize : ∀ n, (∃ x, key x = n ∧ test x) → ∃ x, test x ∧ ∀ y, key y < key x → ¬test y from
    minimize (key first) ⟨first, rfl, found⟩
  intro n
  induction n using Nat.strongRecOn with
  | ind n smaller =>
    rintro ⟨x, indexed, yes⟩
    by_cases prior : ∃ y, key y < n ∧ test y
    · obtain ⟨y, less, holds⟩ := prior
      exact smaller (key y) less ⟨y, rfl, holds⟩
    · exact ⟨x, yes, fun y less holds => prior ⟨y, indexed ▸ less, holds⟩⟩

private def WinCoversEarlier (run : Run) (n : Nat) : Prop :=
  ∀ win ∈ run.wins, win.campaign.term.toNat = n →
    ∀ record ∈ run.cluster.commits, record.term < win.campaign.term → record.entries <+: win.entries

private def WinnersAgree (run : Run) (n : Nat) : Prop :=
  ∀ a ∈ run.wins, ∀ b ∈ run.wins, a.campaign.term.toNat = n → b.campaign.term.toNat = n →
    a.campaign.candidate = b.campaign.candidate

private theorem Reached.term_safety {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) (n : Nat) : WinCoversEarlier run n ∧ WinnersAgree run n := by
  induction n using Nat.strongRecOn with
  | ind n older =>
    have complete : WinCoversEarlier run n := by
      intro target elected round record committed beforeWin
      apply Classical.byContradiction
      intro missing
      let bad (prior : CommitRecord) : Prop := prior ∈ run.cluster.commits ∧ prior.term < target.campaign.term ∧
        ∃ win ∈ run.wins, win.campaign.term.toNat = n ∧ ¬ prior.entries <+: win.entries
      obtain ⟨leastTerm, badAtTerm, firstTerm⟩ := exists_minimal_key (fun p : CommitRecord => p.term.toNat) bad
        ⟨record, committed, beforeWin, target, elected, round, missing⟩
      obtain ⟨least, ⟨⟨stored, earlierWin, win, won, atRound, absent⟩, term⟩, firstIndex⟩ :=
        exists_minimal_key (fun p : CommitRecord => p.entries.length) (fun p => bad p ∧ p.term = leastTerm.term)
          ⟨leastTerm, badAtTerm, rfl⟩
      have low : least.term.toNat < n := round ▸ UInt64.lt_iff_toNat_lt.mp earlierWin
      obtain ⟨before, _, prior, later, taken, choice⟩ := reached.commit_has_quorum stored
      have path := (Continues.next .here _ taken).trans later
      obtain ⟨leader, winning, owner, ballotTerm, initial⟩ := choice.writer_win prior
      have wonEarlier := path.wins_subset winning

      have writer : ∀ other ∈ run.wins, other.campaign.term = least.term → other.campaign.candidate = least.leader := by
        intro other member same
        exact ((older least.term.toNat low).2 other member leader wonEarlier
          (congrArg UInt64.toNat same) (congrArg UInt64.toNat ballotTerm)).trans owner
      have already : ∀ p ∈ run.cluster.commits, p.term < least.term → p.entries <+: least.entries := by
        intro p member beforeLeast
        exact ((older least.term.toNat low).1 leader wonEarlier (congrArg UInt64.toNat ballotTerm) p member
          (ballotTerm.symm ▸ beforeLeast)).trans initial
      have carried : ∀ other ∈ run.wins, least.term < other.campaign.term → other.campaign.term < target.campaign.term →
          least.entries <+: other.entries := by
        intro other member afterLeast beforeTarget
        have lower : other.campaign.term.toNat < n := round ▸ UInt64.lt_iff_toNat_lt.mp beforeTarget
        exact (older other.campaign.term.toNat lower).1 other member rfl least stored afterLeast

      have completeTerm := choice.term_covers_prefix_on_sides prior path unique earlierWin writer carried
        (fun other member same missing => by
          apply choice.common_side_for_later_win prior path unique member missing writer already
          · intro intermediate known afterLeast beforeOther
            exact carried intermediate known afterLeast (same ▸ beforeOther)
          · intro p recorded ordering
            apply Classical.byContradiction
            intro notCovered
            have beforeOther : p.term < target.campaign.term := by
              rcases ordering with low | ⟨equal, _⟩
              · exact UInt64.lt_trans low earlierWin
              · exact equal.symm ▸ earlierWin
            have failure : bad p := ⟨path.keeps_commits recorded, beforeOther, other, member, round ▸ congrArg UInt64.toNat same,
              notCovered⟩
            rcases ordering with priorTerm | ⟨equal, short⟩
            · exact firstTerm p (term ▸ UInt64.lt_iff_toNat_lt.mp priorTerm) failure
            · exact firstIndex p short ⟨failure, equal.trans term⟩)
      exact absent (completeTerm win won (UInt64.toNat_inj.mp (atRound.trans round.symm)))

    refine ⟨complete, ?_⟩
    intro a first b second termA termB
    exact reached.same_candidate_with_earlier_commits unique first second (UInt64.toNat_inj.mp (termA.trans termB.symm))
      (complete a first termA) (complete b second termB)

structure SafeHistory (run : Run) : Prop where
  unique_writes : UniqueWrites run.cluster.proposals
  leader_complete : ∀ win ∈ run.wins, ∀ record ∈ run.cluster.commits,
    record.term < win.campaign.term → record.entries <+: win.entries
  election_agrees : ∀ a ∈ run.wins, ∀ b ∈ run.wins, a.campaign.term = b.campaign.term →
    a.campaign.candidate = b.campaign.candidate

private theorem Reached.safety_of_unique_writes {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) : SafeHistory run where
  unique_writes := unique
  leader_complete win won := (reached.term_safety unique win.campaign.term.toNat).1 win won rfl
  election_agrees a wonA b wonB same := (reached.term_safety unique a.campaign.term.toNat).2 a wonA b wonB rfl
    (congrArg UInt64.toNat same.symm)

/-- The history adds a write only after its writer won. Use election
agreement just before that write to preserve uniqueness. Then use the
term argument on the new history, including any new wins and commits. -/
theorem Reached.safe_history {rules : Rules} {run : Run} (reached : Reached rules run) : SafeHistory run := by
  -- Extend the safe history by one event. The induction hypothesis lets us reason about
  -- every write already in the log.
  induction reached with
  | initial => exact ⟨by simp [UniqueWrites], by simp, by simp⟩
  | @next before after prior event taken known =>
    have reached := Reached.next prior event taken
    apply reached.safety_of_unique_writes
    rcases (step_writes taken).proposals with unchanged | ⟨write, written⟩
    · exact unchanged ▸ known.unique_writes
    obtain ⟨voters, ballot, elected, leading⟩ := written.leader
    obtain ⟨active, membership⟩ := Run.leader_ballot_on_disk leading
    obtain ⟨win, won, _, sameBallot, _⟩ := prior.live_winner write.leader active (membership.symm ▸ elected)
    have candidate := (prior.grant_ledger.campaigns write.leader ballot active).1
    have round := (prior.ballots_at_term write.leader ballot active).trans written.term.symm
    have owner : ∀ other ∈ before.cluster.proposals, write.entry.term = other.entry.term → write.leader = other.leader := by
      intro other member term
      obtain ⟨earlier, recorded, earlierOwner, earlierTerm, _⟩ := prior.write_has_winner member
      have sameTerm := sameBallot ▸ round.trans (term.trans earlierTerm.symm)
      have writer : win.campaign.candidate = write.leader := sameBallot ▸ candidate
      exact writer.symm.trans ((known.election_agrees win won earlier recorded sameTerm).trans earlierOwner)

    intro a first b second term index
    rcases List.mem_cons.mp (written.added ▸ first) with equal | oldA <;>
      rcases List.mem_cons.mp (written.added ▸ second) with other | oldB
    · exact equal.trans other.symm
    · subst a
      exact reached.writes_same_writer_term_index first second (owner b oldB term) term index
    · subst b
      exact reached.writes_same_writer_term_index first second (owner a oldA term.symm).symm term index
    · exact known.unique_writes a oldA b oldB term index

private theorem Reached.commit_prefix_in_newer_term {rules : Rules} {run : Run} (reached : Reached rules run)
    {a b : CommitRecord} (first : a ∈ run.cluster.commits) (second : b ∈ run.cluster.commits)
    (older : a.term < b.term) : a.entries <+: b.entries := by
  obtain ⟨_, _, atChoice, later, taken, choice⟩ := reached.commit_has_quorum second
  obtain ⟨win, won, _, term, starts⟩ := choice.writer_win atChoice
  have elected := ((Continues.next .here _ taken).trans later).wins_subset won
  exact (reached.safe_history.leader_complete win elected a first (term.symm ▸ older)).trans starts

/-- The chosen prefixes agree through the shorter one. A newer writer
starts with the earlier commit. Commits in one term use one writer. -/
theorem Reached.commit_prefixes_compare {rules : Rules} {run : Run} (reached : Reached rules run)
    {a b : CommitRecord} (first : a ∈ run.cluster.commits) (second : b ∈ run.cluster.commits) :
    a.entries <+: b.entries ∨ b.entries <+: a.entries := by
  by_cases inOrder : a.term ≤ b.term
  · rcases UInt64.lt_or_eq_of_le inOrder with older | same
    · exact Or.inl (reached.commit_prefix_in_newer_term first second older)
    obtain ⟨electionA, wonA, ownerA, roundA⟩ := reached.commit_writer_in_term first
    obtain ⟨electionB, wonB, ownerB, roundB⟩ := reached.commit_writer_in_term second
    have leader := reached.safe_history.election_agrees electionA wonA electionB wonB
      (roundA.trans (same.trans roundB.symm))
    have writer : a.leader = b.leader := ownerA.symm.trans (leader.trans ownerB)

    obtain ⟨_, _, atA, laterA, tookA, chooseA⟩ := reached.commit_has_quorum first
    obtain ⟨_, _, atB, laterB, tookB, chooseB⟩ := reached.commit_has_quorum second
    obtain ⟨write, member, owner, term, chosen⟩ := chooseA.original_write atA
    have recorded := ((Continues.next .here _ tookA).trans laterA).keeps_proposals member
    exact chosen ▸ chooseB.compare_own_write atB ((Continues.next .here _ tookB).trans laterB)
      recorded (owner.trans writer) (term.trans same)
  · have older : b.term < a.term := UInt64.lt_iff_toNat_lt.mpr
      (Nat.lt_of_not_ge fun order => inOrder (UInt64.le_iff_toNat_le.mpr order))
    exact Or.inr (reached.commit_prefix_in_newer_term second first older)

private theorem Reached.read_floor_through_term {rules : Rules} {run : Run} (reached : Reached rules run)
    (leader : Peer) {campaign : Campaign} (active : (run.cluster.nodes leader).campaign = some campaign)
    (electedHere : elected (run.startingVoters leader) campaign = true)
    (ready : ∃ record ∈ run.cluster.commits, record.term = campaign.term)
    {prior : CommitRecord} (recorded : prior ∈ run.cluster.commits) (through : prior.term ≤ campaign.term) :
    prior.entries.length ≤ (run.cluster.nodes leader).committed := by
  obtain ⟨reader, reading, _, ballot, _⟩ := reached.live_winner leader active electedHere
  have diskTerm := reached.ballots_at_term leader campaign active
  have owns := (reached.grant_ledger.campaigns leader campaign active).1
  have inTerm {record : CommitRecord} (chosen : record ∈ run.cluster.commits) (term : record.term = campaign.term) :
      record.entries.length ≤ (run.cluster.nodes leader).committed := by
    obtain ⟨writer, wrote, source, round⟩ := reached.commit_writer_in_term chosen
    have same := reached.safe_history.election_agrees writer wrote reader reading (round.trans (term.trans
      (congrArg Campaign.term ballot).symm))
    have sameLeader : record.leader = leader := source.symm.trans (same.trans ((congrArg Campaign.candidate ballot).trans owns))
    have prefixAtReader := reached.own_commit_in_live_campaign chosen (sameLeader.symm ▸ active)
      (sameLeader.symm ▸ (diskTerm.symm.trans term.symm))
    have fits := prefixAtReader.length_le
    rw [sameLeader, List.length_take] at fits
    exact Nat.le_trans fits (Nat.min_le_left _ _)

  rcases UInt64.lt_or_eq_of_le through with older | same
  · obtain ⟨current, chosen, term⟩ := ready
    exact Nat.le_trans (reached.commit_prefix_in_newer_term recorded chosen (term.symm ▸ older)).length_le (inTerm chosen term)
  · exact inTerm recorded same

/-- A live leader that has committed in its term knows every commit
recorded so far if no higher term has elected a leader. A fresh read
round still needs to rule out such a win. -/
theorem Reached.read_floor_without_higher_win {rules : Rules} {run : Run} (reached : Reached rules run)
    (leader : Peer) {campaign : Campaign} (active : (run.cluster.nodes leader).campaign = some campaign)
    (electedHere : elected (run.startingVoters leader) campaign = true)
    (ready : ∃ record ∈ run.cluster.commits, record.term = campaign.term)
    (noHigher : ∀ win ∈ run.wins, win.campaign.term ≤ campaign.term)
    {prior : CommitRecord} (recorded : prior ∈ run.cluster.commits) :
    prior.entries.length ≤ (run.cluster.nodes leader).committed := by
  obtain ⟨writer, wrote, _, term⟩ := reached.commit_writer_in_term recorded
  exact reached.read_floor_through_term leader active electedHere ready recorded (term ▸ noHigher writer wrote)

private theorem take_eq_of_common_prefix {entries a b : List Entry} {through : Nat}
    (fits : through ≤ entries.length) (left : entries <+: a) (right : entries <+: b) : a.take through = b.take through := by
  have cut {log : List Entry} (has : entries <+: log) : entries.take through = log.take through := by
    rw [List.prefix_iff_eq_take.mp has, List.take_take, Nat.min_eq_left fits]
  exact (cut left).symm.trans (cut right)

/-- Two replicas that learned a commit through an index have the same
prefix through that index. The replicas can have learned it in different
terms and from different current voter sets. -/
theorem Reached.disk_commits_agree {rules : Rules} {run : Run} (reached : Reached rules run)
    (a b : Peer) (through : Nat) (left : through ≤ (run.cluster.nodes a).committed)
    (right : through ≤ (run.cluster.nodes b).committed) :
    (run.cluster.nodes a).entries.take through = (run.cluster.nodes b).entries.take through := by
  -- Two empty prefixes agree immediately. A positive length gives us a last entry to trace.
  by_cases empty : through = 0
  · simp [empty]
  have positive := Nat.pos_of_ne_zero empty
  have unique := reached.safe_history.unique_writes
  obtain ⟨x, first, xFits, copiedA⟩ := reached.node_commit_has_prefix unique a (Nat.lt_of_lt_of_le positive left)
  obtain ⟨y, second, yFits, copiedB⟩ := reached.node_commit_has_prefix unique b (Nat.lt_of_lt_of_le positive right)

  have atA := (List.take_prefix_take_left left).trans copiedA
  have atB := (List.take_prefix_take_left right).trans copiedB
  rcases reached.commit_prefixes_compare first second with intoB | intoA
  · have shared := take_eq_of_common_prefix (Nat.le_trans left xFits) (List.prefix_refl _) intoB
    exact take_eq_of_common_prefix (by simp [List.length_take_of_le (Nat.le_trans left xFits)]) atA (shared.symm ▸ atB)
  · have shared := take_eq_of_common_prefix (Nat.le_trans right yFits) intoA (List.prefix_refl _)
    exact take_eq_of_common_prefix (by simp [List.length_take_of_le (Nat.le_trans right yFits)]) (shared ▸ atA) atB

/-- A committed entry comes from a write on the writer's disk when the
quorum chose it. The proposal stays in the history after a restart. -/
theorem Reached.commit_entry_origin {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) {offset : Nat} {entry : Entry}
    (present : record.entries[offset]? = some entry) : Issued run.cluster.proposals offset entry := by
  obtain ⟨before, _, source, later, taken, choice⟩ := reached.commit_has_quorum recorded
  have path : Continues rules before run := (Continues.next .here _ taken).trans later
  have inside := (List.getElem?_eq_some_iff.mp present).1
  rw [choice.chosen, List.length_take] at inside
  rw [choice.chosen, List.getElem?_take_of_lt (Nat.lt_min.mp inside).1] at present
  obtain ⟨write, member, index, same⟩ := source.disk_entry_origin present
  exact ⟨write, path.keeps_proposals member, index, same⟩

/-- A new proposal cannot commit at an index that was committed when
its caller invoked the write. Compare the two commits and find the
original write at that index. -/
theorem Continues.new_proposal_after_invocation {rules : Rules} {invocation response : Run}
    (later : Continues rules invocation response) (atInvocation : Reached rules invocation)
    {write : Proposal} (fresh : write ∉ invocation.cluster.proposals) (wrote : write ∈ response.cluster.proposals)
    {record : CommitRecord} (recorded : record ∈ response.cluster.commits)
    (committed : record.entries[write.prior.length]? = some write.entry)
    {prior : CommitRecord} (earlier : prior ∈ invocation.cluster.commits) :
    prior.entries.length ≤ write.prior.length := by
  apply Nat.le_of_not_gt
  intro before
  have reached := later.reached atInvocation
  have earlierEntry : prior.entries[write.prior.length]? = some write.entry := by
    rcases reached.commit_prefixes_compare (later.keeps_commits earlier) recorded with intoRecord | intoPrior
    · rw [List.getElem?_eq_getElem before]
      exact (List.prefix_iff_getElem?.mp intoRecord _ before).symm.trans committed
    · have inside := (List.getElem?_eq_some_iff.mp committed).1
      rw [List.getElem?_eq_getElem inside] at committed
      exact (List.prefix_iff_getElem?.mp intoPrior _ inside).trans committed
  obtain ⟨original, member, slot, entry⟩ := atInvocation.commit_entry_origin earlier earlierEntry
  have same := reached.safe_history.unique_writes original (later.keeps_proposals member) write wrote
    (congrArg Entry.term entry) slot
  exact fresh (same ▸ member)

/-- A commit can name a prefix after the writer's disk no longer has
it. Compare the disk at the commit step with the receiver's disk now. -/
theorem Reached.commit_matches_disk {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) (peer : Peer) :
    TermPrefixesAgree record.entries (run.cluster.nodes peer).entries := by
  obtain ⟨before, _, source, later, committed, choice⟩ := reached.commit_has_quorum recorded
  have path : Continues rules before run := (Continues.next .here _ committed).trans later
  have unique := reached.safe_history.unique_writes
  have origin := (source.prefix_origins (unique.of_subset path.keeps_proposals)).disk record.leader
  have traced := traces_of_prefix origin (choice.chosen.symm ▸ List.take_prefix record.index _)
  exact Traces.agree unique (traced.carry path.keeps_proposals) ((reached.prefix_origins unique).disk peer)

/-- If the receiver has learned commit through an index, it agrees with
any recorded commit that reaches the same index. -/
theorem Reached.known_commit_matches_record {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) (peer : Peer) {index : Nat}
    (known : index ≤ (run.cluster.nodes peer).committed) (covered : index ≤ record.entries.length) :
    (run.cluster.nodes peer).entries.take index = record.entries.take index := by
  by_cases empty : index = 0
  · simp [empty]
  have positive := Nat.pos_of_ne_zero empty
  obtain ⟨source, chosen, fits, copied⟩ := reached.node_commit_has_prefix reached.safe_history.unique_writes peer
    (Nat.lt_of_lt_of_le positive known)
  have disk := take_eq_of_common_prefix (through := index) (by simpa only [List.length_take_of_le fits] using known)
    copied (List.take_prefix _ _)
  rcases reached.commit_prefixes_compare chosen recorded with intoRecord | intoSource
  · exact disk.trans (take_eq_of_common_prefix (Nat.le_trans known fits) (List.prefix_refl _) intoRecord)
  · exact disk.trans (take_eq_of_common_prefix covered intoSource (List.prefix_refl _))

/-- The lowest higher win shares a majority side with the reader.
The winner starts with the commits that drained the reader's voter
writes. Its own voter writes come from terms no higher than the
reader's, so their drained commits are on the reader's disk. -/
theorem Reached.lowest_higher_win_shares_side {rules : Rules} {run : Run} (reached : Reached rules run)
    (leader : Peer) {campaign : Campaign} (active : (run.cluster.nodes leader).campaign = some campaign)
    (electedHere : elected (run.startingVoters leader) campaign = true)
    (ready : ∃ record ∈ run.cluster.commits, record.term = campaign.term)
    {win : Win} (won : win ∈ run.wins) (higher : campaign.term < win.campaign.term)
    (least : ∀ other ∈ run.wins, campaign.term < other.campaign.term → win.campaign.term ≤ other.campaign.term) :
    ∃ side, (rules.membership (run.cluster.nodes leader)).configuration.HasSide side ∧ win.configuration.HasSide side := by
  have safe := reached.safe_history
  obtain ⟨voters, origin⟩ := reached.winner_voters_from_commit safe.unique_writes won
  rw [voters]
  apply (reached.disk_voters_from_commit safe.unique_writes leader).common_side origin
  · intro write _ _ copied _ record committed drained
    have onReader : write.entry ∈ (run.cluster.nodes leader).entries := copied.subset (by simp)
    have written := (reached.ballots_at_term leader campaign active).symm ▸ (reached.disk_terms leader).past write.entry onReader
    exact drained.covers.trans (safe.leader_complete win won record committed
      (UInt64.lt_of_le_of_lt (UInt64.le_trans drained.term written) higher))
  · intro write original _ copied _ record committed drained
    have onWinner : write.entry ∈ win.entries := copied.subset (by simp)
    have below := reached.winner_entries_before_term won write.entry onWinner
    obtain ⟨writer, saved, _, term, _⟩ := reached.write_has_winner original
    have written : write.entry.term ≤ campaign.term := UInt64.not_lt.mp fun newer =>
      UInt64.not_le.mpr below (term ▸ least writer saved (term.symm ▸ newer))
    have known := reached.read_floor_through_term leader active electedHere ready committed (UInt64.le_trans drained.term written)
    have same := reached.known_commit_matches_record committed leader known (Nat.le_refl _)
    exact drained.covers.trans (List.prefix_iff_eq_take.mpr (by simpa using same.symm))

private theorem least_higher_win {wins : List Win} {term : UInt64}
    (existsWin : ∃ win ∈ wins, term < win.campaign.term) :
    ∃ win ∈ wins, term < win.campaign.term ∧
      ∀ other ∈ wins, term < other.campaign.term → win.campaign.term ≤ other.campaign.term := by
  induction wins with
  | nil => simp at existsWin
  | cons head tail ih =>
    -- Pick the first term above the one under examination. An intervening configuration
    -- change could change which quorums intersect.
    by_cases below : ∃ win ∈ tail, term < win.campaign.term
    · obtain ⟨least, found, higher, lower⟩ := ih below
      by_cases first : term < head.campaign.term
      · rcases UInt64.le_total head.campaign.term least.campaign.term with headLeast | tailLeast
        · refine ⟨head, by simp, first, ?_⟩
          intro other member above
          rcases List.mem_cons.mp member with rfl | later
          · exact UInt64.le_refl _
          · exact UInt64.le_trans headLeast (lower other later above)
        · refine ⟨least, List.mem_cons_of_mem _ found, higher, ?_⟩
          intro other member above
          rcases List.mem_cons.mp member with rfl | later
          · exact tailLeast
          · exact lower other later above
      · refine ⟨least, List.mem_cons_of_mem _ found, higher, ?_⟩
        intro other member above
        rcases List.mem_cons.mp member with rfl | later
        · exact (first above).elim
        · exact lower other later above
    · obtain ⟨win, member, higher⟩ := existsWin
      rcases List.mem_cons.mp member with rfl | later
      · refine ⟨win, by simp, higher, ?_⟩
        intro other member above
        rcases List.mem_cons.mp member with rfl | later
        · exact UInt64.le_refl _
        · exact (below ⟨other, later, above⟩).elim
      · exact (below ⟨win, later, higher⟩).elim

/-- If each peer in a read quorum has the reader's term on disk at or
since invocation, there was no higher win at invocation. The first
higher term would have a voter in both quorums. Its durable vote rules
out the lower term at that voter for the rest of the history. -/
theorem Reached.read_contacts_exclude_higher_win {rules : Rules} {run : Run} (reached : Reached rules run)
    (leader : Peer) {campaign : Campaign} (active : (run.cluster.nodes leader).campaign = some campaign)
    (electedHere : elected (run.startingVoters leader) campaign = true)
    (ready : ∃ record ∈ run.cluster.commits, record.term = campaign.term)
    (contacts : Peer → Bool) (quorum : hasQuorum (rules.membership (run.cluster.nodes leader)).configuration contacts = true)
    (fresh : ∀ voter, contacts voter = true → ∃ written, Continues rules run written ∧
      (written.cluster.nodes voter).hard.term = campaign.term) :
    ∀ win ∈ run.wins, win.campaign.term ≤ campaign.term := by
  intro win won
  apply UInt64.not_lt.mp
  intro higher
  obtain ⟨first, recorded, laterTerm, least⟩ := least_higher_win ⟨win, won, higher⟩
  obtain ⟨side, readerSide, winSide⟩ := reached.lowest_higher_win_shares_side leader active electedHere ready recorded laterTerm least
  obtain ⟨election, grants⟩ := reached.winning_quorum recorded
  obtain ⟨voter, _, heard, voted⟩ := quorums_intersect_on _ _ side _ _ readerSide winSide quorum election
  obtain ⟨written, later, term⟩ := fresh voter heard
  have held := reached.grant_ledger.durable _ (grants voter (List.contains_iff_mem.mp voted))
  have onDisk : first.campaign.term ≤ (run.cluster.nodes voter).hard.term := by
    rcases held with earlier | ⟨same, _⟩
    · exact UInt64.le_of_lt earlier
    · exact same ▸ UInt64.le_refl _
  exact UInt64.not_le.mpr laterTerm (term ▸ UInt64.le_trans onDisk (later.progress voter).term)

end QuorumKit.Raft.History.Changing
