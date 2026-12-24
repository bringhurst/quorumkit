import QuorumKit.ClusterHistory

namespace QuorumKit.ClusterHistory.Changing.Examples

def rules : Rules := {
  initial := .stable [1]
  decode := fun command => match command with
    | 100 => .barrier
    | 101 => .voters (.joint [1] [2])
    | 102 => .voters (.stable [2])
    | 103 => .voters (.joint [2] [3])
    | 104 => .voters (.stable [3])
    | _ => .data
}

def ship (sender recipient : Peer) (previous count : Nat) : List Event :=
  [.send sender recipient previous count, .append 0, .count 0]

def play (events : List Event) : Option Run := events.foldlM (step rules) {}

theorem play_continues (events : List Event) {first before after : Run}
    (path : Continues rules first before)
    (played : events.foldlM (step rules) before = some after) : Continues rules first after := by
  induction events generalizing before with
  | nil =>
    cases Option.some.inj played
    exact path
  | cons event rest ih =>
    cases taken : step rules before event with
    | none => simp [List.foldlM_cons, taken] at played
    | some next =>
      apply ih (.next path event taken)
      simpa [List.foldlM_cons, taken] using played

theorem play_reaches (events : List Event) {before after : Run}
    (reached : Reached rules before) (played : events.foldlM (step rules) before = some after) : Reached rules after :=
  (play_continues events .here played).reached reached

private def learnerReady : List Event :=
  [.start 1 .written, .propose 1 100, .commit 1] ++ ship 1 2 0 1

private def survivingConfiguration (survives : Bool) : Option (Configuration × Nat) :=
  (play (learnerReady ++ [.failConfigure 1 101 (.start [2]) survives, .restart 1, .start 1 .written])).bind
    fun run => (run.replica rules 1).role.ballot.map fun (configuration, _) => (configuration, run.wins.length)

-- The second ballot is live in both cases. It can win on its self vote
-- only when the failed write left the old configuration on disk.
#guard survivingConfiguration false = some (.stable [1], 2)
#guard survivingConfiguration true = some (.joint [1] [2], 1)

#guard (play (learnerReady ++ [.failConfigure 1 101 (.start [2]) true, .send 1 2 1 1])).isNone

private def interruptedJointWrite : List Event :=
  learnerReady ++ [.failConfigure 1 101 (.start [2]) true, .restart 1]

-- The reopened replica forgot commit. The new record still has the
-- original prefix in the write history.
#guard (play interruptedJointWrite).bind (fun run => do
    let write ← run.cluster.proposals.head?
    some (write.leader, write.prior, write.entry, (run.cluster.nodes 1).committed)) =
  some (1, [⟨1, 100⟩], ⟨1, 101⟩, 0)

example {run : Run} (played : play interruptedJointWrite = some run)
    (recorded : (⟨1, [⟨1, 100⟩], ⟨1, 101⟩⟩ : Proposal) ∈ run.cluster.proposals) :
    ∃ before, Reached rules before ∧ (before.cluster.nodes 1).entries = [⟨1, 100⟩] ∧
      1 ≤ (before.cluster.nodes 1).committed := by
  have decoded : (rules.decode 101).configuration = some (.joint [1] [2]) := rfl
  obtain ⟨before, _, _, reached, _, _, _, log, _, drained, _, _⟩ :=
    (play_reaches _ .initial played).configuration_write_drained recorded decoded
  exact ⟨before, reached, log.symm, drained⟩

private def jointSteps : List Event :=
  [.configure 1 101 (.start [2])] ++ ship 1 2 1 1 ++ [.commit 1]

def firstJoint : List Event := learnerReady ++ jointSteps

#guard (play learnerReady).bind (fun before => do
    let after ← jointSteps.foldlM (step rules) before
    let old := before.cluster.nodes 1
    let next := after.cluster.nodes 1
    some (old.hard.term, next.hard.term, old.committed, next.committed, next.campaign.isSome)) =
  some (1, 1, 1, 2, true)

example {before after : Run} (played : jointSteps.foldlM (step rules) before = some after)
    (term : (before.cluster.nodes 1).hard.term = (after.cluster.nodes 1).hard.term)
    {campaign : Campaign} (active : (after.cluster.nodes 1).campaign = some campaign) :
    (before.cluster.nodes 1).entries.take (before.cluster.nodes 1).committed <+:
      (after.cluster.nodes 1).entries.take (after.cluster.nodes 1).committed :=
  (play_continues jointSteps .here played).commit_prefix_in_campaign 1 term active

#guard (play firstJoint).map (fun run => run.cluster.commits.map fun record =>
    (record.term, record.entries.map Entry.command)) = some [(1, [100, 101]), (1, [100])]

example {run : Run} (played : play firstJoint = some run) {record : CommitRecord}
    (recorded : record ∈ run.cluster.commits) {campaign : Campaign}
    (active : (run.cluster.nodes record.leader).campaign = some campaign)
    (term : (run.cluster.nodes record.leader).hard.term = record.term) :
    let node := run.cluster.nodes record.leader
    record.entries <+: node.entries.take node.committed :=
  (play_reaches _ .initial played).own_commit_in_live_campaign recorded active term

example {run : Run} (played : play firstJoint = some run) {record : CommitRecord}
    (recorded : record ∈ run.cluster.commits) :
    ∃ before : Run, ∃ write ∈ before.cluster.proposals, write.leader = record.leader ∧
      write.entry.term = record.term ∧ write.prior ++ [write.entry] = record.entries := by
  obtain ⟨before, _, reached, _, _, choice⟩ := (play_reaches _ .initial played).commit_has_quorum recorded
  exact ⟨before, choice.original_write reached⟩

#guard (play firstJoint).bind (fun run => do
    let later ← run.cluster.commits[0]?
    let earlier ← run.cluster.commits[1]?
    let voters := rules.membership { entries := later.entries }
    let atCut := rules.membership { entries := earlier.entries }
    some (voters.index, atCut.index, atCut.configuration.transitionSide)) = some (2, 0, [1])

example {run : Run} (played : play firstJoint = some run) {record : CommitRecord}
    (recorded : record ∈ run.cluster.commits) (unique : UniqueWrites run.cluster.proposals) :
    ∃ before : Run, (∀ older ∈ before.cluster.commits, older ∈ run.cluster.commits) ∧
      VotersFromCommit rules before record.entries (rules.membership { entries := record.entries }) := by
  obtain ⟨before, _, reached, later, taken, choice⟩ := (play_reaches _ .initial played).commit_has_quorum recorded
  have path := (Continues.next .here _ taken).trans later
  exact ⟨before, fun _ member => path.keeps_commits member,
    choice.voters_from_commit reached (unique.of_subset path.keeps_proposals)⟩

-- The receiver relearns commit from a heartbeat queued before both
-- replicas stopped. The sending leader does not need to reopen.
private def learnedJointAfterReopen : List Event :=
  firstJoint ++ [.send 1 2 2 0, .crash 1, .crash 2, .restart 2, .append 0]

#guard (play learnedJointAfterReopen).map (fun run =>
    ((run.cluster.nodes 1).online, (run.cluster.nodes 2).committed, (run.cluster.nodes 2).entries)) =
  some (false, 2, [⟨1, 100⟩, ⟨1, 101⟩])

example {run : Run} (played : play learnedJointAfterReopen = some run)
    (unique : UniqueWrites run.cluster.proposals) (learned : (run.cluster.nodes 2).committed = 2) :
    ∃ record ∈ run.cluster.commits, record.term ≤ (run.cluster.nodes 2).hard.term ∧
      2 ≤ record.entries.length ∧ record.entries.take 2 <+: (run.cluster.nodes 2).entries := by
  have positive : 0 < (run.cluster.nodes 2).committed := learned ▸ (by decide : 0 < 2)
  have known := (play_reaches _ .initial played).learned_commit_term unique 2 positive
  simpa only [learned] using known

example {run : Run} (played : play interruptedJointWrite = some run)
    (unique : UniqueWrites run.cluster.proposals)
    (recorded : (⟨1, [⟨1, 100⟩], ⟨1, 101⟩⟩ : Proposal) ∈ run.cluster.proposals) :
    ∃ before, Reached rules before ∧ ∃ record ∈ before.cluster.commits,
      record.term ≤ 1 ∧ [⟨1, 100⟩] <+: record.entries ∧
      (record.leader = 1 → record.term = 1 → record.entries = [⟨1, 100⟩]) := by
  have decoded : (rules.decode 101).configuration = some (.joint [1] [2]) := rfl
  obtain ⟨before, _, _, record, reached, _, _, _, member, drained⟩ :=
    (play_reaches _ .initial played).configuration_write_after_commit unique recorded decoded (by decide)
  exact ⟨before, reached, record, member, drained.term, drained.covers, drained.same_writer_term⟩

private def beforeJointCampaign : List Event := firstJoint ++ [.crash 1, .restart 1]

private def jointCampaign : List Event := beforeJointCampaign ++ [.start 2 .written]

private def queuedVote (events : List Event) : Option (Peer × Peer × UInt64 × UInt64 × UInt64) := do
  let run ← play events
  let .request voter request ← run.cluster.network[0]? | none
  some (voter, request.candidate, request.term, request.lastLogTerm, request.lastLogIndex)

#guard queuedVote jointCampaign = some (1, 2, 2, 1, 2)
#guard (queuedVote (firstJoint ++ [.crash 1, .restart 1, .start 2 .survived])).isNone
#guard queuedVote (jointCampaign ++ [.drop 1, .crash 2, .restart 2]) = some (1, 2, 2, 1, 2)
#guard (queuedVote (jointCampaign ++ [.drop 0])).isNone

def diskLogAt (peer : Peer) (events : List Event) :=
  (play events).map fun run => (run.cluster.nodes peer).diskLog

#guard diskLogAt 1 learnerReady = some ([⟨1, 100⟩], 1, 1)
#guard diskLogAt 1 (learnerReady ++ [.failConfigure 1 101 (.start [2]) false, .restart 1]) = diskLogAt 1 learnerReady
#guard diskLogAt 1 (learnerReady ++ [.failConfigure 1 101 (.start [2]) true, .restart 1]) = some ([⟨1, 100⟩, ⟨1, 101⟩], 1, 2)

#guard diskLogAt 2 (firstJoint ++ [.start 2 .survived, .restart 2]) = diskLogAt 2 firstJoint
#guard diskLogAt 1 (jointCampaign ++ [.request 0 .survived, .restart 1]) = diskLogAt 1 jointCampaign
#guard diskLogAt 2 (jointCampaign ++ [.request 0 .written, .reply 0]) = diskLogAt 2 jointCampaign

#guard (play (jointCampaign ++ [.request 0 .survived, .reply 0])).isNone

-- The vote reply elects the joint candidate. Its write and the log at
-- election are still in the history after the writer stops and reopens.
def jointWinnerWrite : List Event :=
  jointCampaign ++ [.request 0 .written, .reply 0, .propose 2 100, .crash 2, .restart 2]

#guard (play jointWinnerWrite).bind (fun run => run.wins.head?.map fun win =>
    (win.campaign.candidate, win.campaign.term, win.entries)) = some (2, 2, [⟨1, 100⟩, ⟨1, 101⟩])

#guard (play jointWinnerWrite).bind (fun run => run.cluster.proposals.head?.map fun write =>
    (write.leader, write.prior, write.entry)) = some (2, [⟨1, 100⟩, ⟨1, 101⟩], ⟨2, 100⟩)

example {run : Run} (played : play jointWinnerWrite = some run)
    (recorded : (⟨2, [⟨1, 100⟩, ⟨1, 101⟩], ⟨2, 100⟩⟩ : Proposal) ∈ run.cluster.proposals) :
    ∃ win ∈ run.wins, win.campaign.candidate = 2 ∧ win.campaign.term = 2 ∧ win.entries <+: [⟨1, 100⟩, ⟨1, 101⟩] :=
  (play_reaches _ .initial played).write_has_winner recorded

example {run : Run} (played : play jointWinnerWrite = some run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) {win : Win} (elected : win ∈ run.wins)
    (first : record.term = 1) (second : win.campaign.term = 2) (unique : UniqueWrites run.cluster.proposals)
    (older : ∀ prior ∈ run.cluster.commits, prior.term < record.term → prior.entries <+: record.entries)
    (preceding : ∀ other ∈ run.wins, other.campaign.term = 2 → ∀ prior ∈ run.cluster.commits,
      (prior.term < record.term ∨ prior.term = record.term ∧ prior.entries.length < record.entries.length) →
      prior.entries <+: other.entries)
    (writer : ∀ other ∈ run.wins, other.campaign.term = 1 → other.campaign.candidate = record.leader) :
    record.entries <+: win.entries := by
  obtain ⟨_, _, reached, later, taken, choice⟩ := (play_reaches _ .initial played).commit_has_quorum recorded
  have path := (Continues.next .here _ taken).trans later
  have laterTerm : record.term < 2 := by
    rw [first]
    decide
  have onlyWriter : ∀ other ∈ run.wins, other.campaign.term = record.term → other.campaign.candidate = record.leader :=
    fun other member term => writer other member (term.trans first)
  have noneBetween : ∀ other : Win, record.term < other.campaign.term → other.campaign.term < 2 → False := by
    intro other afterCommit beforeWin
    rw [first] at afterCommit
    have low := UInt64.lt_iff_toNat_lt.mp afterCommit
    have high := UInt64.lt_iff_toNat_lt.mp beforeWin
    change 1 < other.campaign.term.toNat at low
    change other.campaign.term.toNat < 2 at high
    omega

  apply choice.term_covers_prefix_on_sides reached path unique laterTerm onlyWriter _ _ win elected second
  · exact fun other _ olderTerm newerTerm => (noneBetween other olderTerm newerTerm).elim
  · intro other member term missing
    apply choice.common_side_for_later_win reached path unique member missing onlyWriter older
    · exact fun intermediate _ olderTerm newerTerm => (noneBetween intermediate olderTerm (term ▸ newerTerm)).elim
    · exact fun prior stored order => preceding other member term prior (path.keeps_commits stored) order

example {run : Run} (played : play jointWinnerWrite = some run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) {win : Win} (won : win ∈ run.wins)
    (unique : UniqueWrites run.cluster.proposals) (covered : record.entries <+: win.entries)
    (drains : ∀ write ∈ run.cluster.proposals, (rules.membership { entries := win.entries }).index = write.prior.length + 1 →
      write.prior ++ [write.entry] <+: win.entries → ¬ write.prior ++ [write.entry] <+: record.entries →
      ∀ source ∈ run.cluster.commits, DrainingCommit write source → write.prior <+: record.entries) :
    ∃ side, (rules.membership { entries := record.entries }).configuration.HasSide side ∧ win.configuration.HasSide side := by
  have final := play_reaches _ .initial played
  obtain ⟨_, _, reached, later, taken, choice⟩ := final.commit_has_quorum recorded
  have path := (Continues.next .here _ taken).trans later
  have left := choice.voters_from_commit reached (unique.of_subset path.keeps_proposals)
  obtain ⟨voters, right⟩ := final.winner_voters_from_commit unique won
  rw [voters]
  exact left.common_side (left := { entries := record.entries }) (right := { entries := win.entries }) right
    (fun _ _ _ copied missing => (missing (copied.trans covered)).elim) drains

-- The voter can answer a request after its candidate stops. It compares
-- the tip in the queued request, and the stopped candidate cannot win.
#guard (play (jointCampaign ++ [.crash 2, .request 0 .written])).bind (fun (run : Run) =>
    match run.cluster.network[0]? with
    | some (Message.grant vote) => some (vote.voter, vote.term, vote.candidate)
    | _ => none) = some (1, 2, 2)
example {voting after : Run} (played : play (jointCampaign ++ [.crash 2]) = some voting)
    (delivered : step rules voting (.request 0 .written) = some after)
    (sent : after.cluster.network = .grant ⟨1, 2, 2⟩ :: voting.cluster.network) :
    ∃ starting, Reached rules starting ∧
      LogAtLeastAsCurrent (starting.cluster.nodes 2).entries (voting.cluster.nodes 1).entries := by
  obtain ⟨starting, _, reached, _, _, _, compared⟩ :=
    (play_reaches _ .initial played).new_grant_compares_records delivered sent
  exact ⟨starting, reached, compared⟩

private def beforeJointReply : List Event := [.crash 1, .restart 1, .drop 1]

#guard (play (jointCampaign ++ [.request 0 .written] ++ beforeJointReply)).bind (fun run => do
    let .candidate _ campaign := (run.replica rules 2).role | none
    let grant ← run.cluster.grants.head?
    some (campaign.term, (run.cluster.nodes 2).entries.map Entry.command, grant.voter, grant.term, grant.candidate)) =
  some (2, [100, 101], 1, 2, 2)

example {voting voted counting : Run} (played : play jointCampaign = some voting)
    (cast : step rules voting (.request 0 .written) = some voted)
    (missing : (⟨1, 2, 2⟩ : Grant) ∉ voting.cluster.grants) (recorded : (⟨1, 2, 2⟩ : Grant) ∈ voted.cluster.grants)
    (waited : beforeJointReply.foldlM (step rules) voted = some counting) {configuration campaign}
    (role : (counting.replica rules 2).role = .candidate configuration campaign) (term : 2 = campaign.term) :
    LogAtLeastAsCurrent (counting.cluster.nodes 2).entries (voting.cluster.nodes 1).entries :=
  (play_reaches _ .initial played).remote_grant_compares_waiting_log cast missing recorded (by decide)
    (play_continues _ .here waited) role term

private def grantSurvives : List Event := jointCampaign ++ [.request 0 .written] ++ beforeJointReply

private def finishJointCampaign : List Event := [.reply 0, .crash 2, .restart 2]

#guard (play (grantSurvives ++ finishJointCampaign)).bind (fun run => do
    let win ← run.wins.head?
    some (win.campaign.candidate, win.campaign.term, win.entries.map Entry.command,
      win.campaign.votes.contains 1 && win.campaign.votes.contains 2)) = some (2, 2, [100, 101], true)

example {voting voted last : Run} {win : Win} (played : play jointCampaign = some voting)
    (cast : step rules voting (.request 0 .written) = some voted)
    (waited : (beforeJointReply ++ finishJointCampaign).foldlM (step rules) voted = some last)
    (won : win ∈ last.wins) (counted : 1 ∈ win.campaign.votes)
    (missing : (⟨1, win.campaign.term, win.campaign.candidate⟩ : Grant) ∉ voting.cluster.grants)
    (recorded : (⟨1, win.campaign.term, win.campaign.candidate⟩ : Grant) ∈ voted.cluster.grants) :
    LogAtLeastAsCurrent win.entries (voting.cluster.nodes 1).entries :=
  (play_reaches _ .initial played).grant_compares_winner cast (play_continues _ .here waited) won counted missing recorded

example {voting voted last : Run} {win : Win} (played : play beforeJointCampaign = some voting)
    (cast : step rules voting (.start 2 .written) = some voted)
    (waited : ([Event.request 0 .written] ++ beforeJointReply ++ finishJointCampaign).foldlM (step rules) voted = some last)
    (won : win ∈ last.wins) (candidate : win.campaign.candidate = 2) (counted : 2 ∈ win.campaign.votes)
    (missing : (⟨2, win.campaign.term, 2⟩ : Grant) ∉ voting.cluster.grants)
    (recorded : (⟨2, win.campaign.term, 2⟩ : Grant) ∈ voted.cluster.grants) :
    LogAtLeastAsCurrent win.entries (voting.cluster.nodes 2).entries :=
  (play_reaches _ .initial played).grant_compares_winner cast (play_continues _ .here waited) won counted
    (candidate.symm ▸ missing) (candidate.symm ▸ recorded)

example {voting voted last : Run} {win : Win} (played : play jointCampaign = some voting)
    (cast : step rules voting (.request 0 .written) = some voted)
    (waited : (beforeJointReply ++ finishJointCampaign).foldlM (step rules) voted = some last)
    (won : win ∈ last.wins) (counted : 1 ∈ win.campaign.votes)
    (missing : (⟨1, win.campaign.term, win.campaign.candidate⟩ : Grant) ∉ voting.cluster.grants)
    (recorded : (⟨1, win.campaign.term, win.campaign.candidate⟩ : Grant) ∈ voted.cluster.grants)
    (unique : UniqueWrites last.cluster.proposals) {write : Proposal} (member : write ∈ last.cluster.proposals)
    (matched : (voting.cluster.nodes 1).entries[write.prior.length]? = some write.entry)
    (writer : ∀ other ∈ last.cluster.proposals, other.entry.term = write.entry.term → other.leader = write.leader)
    (intervening : ∀ other ∈ last.cluster.proposals, write.entry.term < other.entry.term →
      other.entry.term < win.campaign.term → write.prior ++ [write.entry] <+: other.prior) :
    write.prior ++ [write.entry] <+: win.entries := by
  have votingReached := play_reaches _ .initial played
  have path := play_continues _ .here waited
  have reached := path.reached (Reached.next votingReached _ cast)
  have fresh := votingReached.grant_compares_winner cast path won counted missing recorded
  exact reached.winner_covers_matched_write votingReached unique won member fresh matched writer intervening

#guard (play grantSurvives).bind (fun run => (run.cluster.network[0]?).map fun
  | .grant grant => (grant.voter, grant.candidate, grant.term)
  | _ => (0, 0, 0)) = some (1, 2, 2)

example {run : Run} (played : play grantSurvives = some run)
    (queued : Message.grant ⟨1, 2, 2⟩ ∈ run.cluster.network) :
    GrantHistory.Holds (run.cluster.nodes 2).hard ⟨2, 2, 2⟩ :=
  (play_reaches _ .initial played).grant_has_self_vote queued

example {run : Run} (played : play grantSurvives = some run)
    (queued : Message.grant ⟨1, 2, 2⟩ ∈ run.cluster.network) :
    ∃ starting voting, Reached rules starting ∧ Reached rules voting ∧
      LogAtLeastAsCurrent (starting.cluster.nodes 2).entries (voting.cluster.nodes 1).entries := by
  obtain ⟨starting, _, voting, _, _, prior, delivered, _, _, _, _, _, compared⟩ :=
    (play_reaches _ .initial played).queued_grant_compares_records queued
  exact ⟨starting, voting, prior, delivered, compared⟩

private def interruptedRemoteVote : List Event :=
  jointCampaign ++ [.request 0 .survived, .drop 0, .restart 1]

#guard (play interruptedRemoteVote).map (fun run =>
    run.cluster.grants.take 1 |>.map fun grant => (grant.voter, grant.term, grant.candidate)) = some [(1, 2, 2)]

example {run : Run} (played : play interruptedRemoteVote = some run)
    (recorded : (⟨1, 2, 2⟩ : Grant) ∈ run.cluster.grants) :
    ∃ starting voting, Reached rules starting ∧ Reached rules voting ∧
      LogAtLeastAsCurrent (starting.cluster.nodes 2).entries (voting.cluster.nodes 1).entries := by
  obtain ⟨starting, _, voting, _, _, _, prior, delivered, _, _, _, _, _, _, compared⟩ :=
    (play_reaches _ .initial played).remote_grant_compares_records recorded (by decide)
  exact ⟨starting, voting, prior, delivered, compared⟩

#guard (play (jointCampaign ++ [.crash 2, .request 0 .written, .reply 0])).isNone

#guard (play (jointCampaign ++ [.request 0 .written, .reply 0])).map (fun run =>
    run.wins.map fun win => (win.configuration, win.campaign.term, win.campaign.votes)) =
    some [(.joint [1] [2], 2, [1, 2]), (.stable [1], 1, [1])]

-- The grant is still queued when the candidate restarts its campaign.
-- Counting it cannot elect the candidate in the new term.
#guard (play (jointCampaign ++ [.request 0 .written, .start 2 .written, .reply 1])).map (fun run =>
    run.wins.map (·.campaign.term)) = some [1]

#guard (play (jointCampaign ++ [.drop 0, .crash 2, .restart 2, .start 2 .written])).map (fun run =>
    ((run.cluster.nodes 2).hard.term, run.cluster.grants.take 2 |>.map Grant.term)) = some (3, [3, 2])

end QuorumKit.ClusterHistory.Changing.Examples
