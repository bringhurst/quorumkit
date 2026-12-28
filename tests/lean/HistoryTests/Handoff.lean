import HistoryTests.JointCampaign
import QuorumKit.HistoryChecks.ReplicatedLog

namespace QuorumKit.Raft.History.Changing.Examples

private def interruptedFinalAppend : List Event :=
  firstJoint ++ [.configure 1 102 .finish, .send 1 2 2 1, .failAppend 0 (.suffix 1), .restart 2]

#guard diskLogAt 2 interruptedFinalAppend = some ([⟨1, 100⟩, ⟨1, 101⟩, ⟨1, 102⟩], 1, 3)

-- Compare the committed commands at each observation in this run.
#guard (play interruptedFinalAppend).any fun run =>
  let readings := run.cluster.commits.zipIdx.map fun (commit, reader) =>
    QuorumKit.HistoryChecks.ReplicatedLog.Reading.mk reader (commit.entries.map Entry.command)
  readings.length ≥ 2 && (QuorumKit.HistoryChecks.ReplicatedLog.check readings).isNone

-- The recovered configuration uses the final voters. The earlier joint
-- commit covers the log that the writer drained before that change.
#guard (play interruptedFinalAppend).bind (fun run => do
    let node := run.cluster.nodes 2
    let voters := rules.membership node
    let record ← run.cluster.commits.head?
    some (voters.index, voters.configuration, node.committed, record.entries.map Entry.command)) =
  some (3, .stable [2], 0, [100, 101])

example {run : Run} (played : play interruptedFinalAppend = some run) (unique : UniqueWrites run.cluster.proposals)
    {cut : List Entry} (shared : cut <+: (run.cluster.nodes 2).entries)
    (covers : ∀ record ∈ run.cluster.commits, record.entries <+: cut) :
    (rules.membership (run.cluster.nodes 2)).configuration.HasSide
      (rules.membership { entries := cut }).configuration.transitionSide :=
  ((play_reaches _ .initial played).disk_voters_from_commit unique 2).has_side_after shared
    (fun _ _ record member _ => covers record member)

example {run : Run} (played : play interruptedFinalAppend = some run)
    (present : (run.cluster.nodes 2).entries[2]? = some ⟨1, 102⟩) :
    Issued run.cluster.proposals 2 ⟨1, 102⟩ :=
  (play_reaches _ .initial played).disk_entry_origin present

example {run : Run} (played : play (interruptedFinalAppend ++ [.crash 1]) = some run)
    {append : Append} (queued : run.cluster.network[0]? = some (.append append))
    (index : append.request.prevIndex = 2) (present : append.request.entries[0]? = some ⟨1, 102⟩) :
    Issued run.cluster.proposals 2 ⟨1, 102⟩ := by
  have origin := (play_reaches _ .initial played).queued_entry_origin (List.mem_of_getElem? queued) present
  simpa [index] using origin

-- A heartbeat sent before the final write can arrive after the final
-- entry is on the receiver disk and its sender has stopped.
private def replayBeforeFinalWrite : List Event :=
  firstJoint ++ [.send 1 2 2 0, .configure 1 102 .finish, .send 1 2 2 1,
    .append 0, .drop 0, .drop 0, .crash 1]

#guard (play replayBeforeFinalWrite).bind (fun run => do
    let .append append ← run.cluster.network[0]? | none
    some (append.request.prevIndex, append.through, (run.cluster.nodes 1).online)) = some (2, 2, false)

#guard diskLogAt 2 (replayBeforeFinalWrite ++ [.append 0]) =
  some ([⟨1, 100⟩, ⟨1, 101⟩, ⟨1, 102⟩], 1, 3)

example {run after : Run} (played : play replayBeforeFinalWrite = some run)
    {append : Append} (queued : run.cluster.network[0]? = some (.append append))
    (taken : step rules run (.append 0) = some after)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals)
    (writer : append.sender = write.leader) (term : append.term = write.entry.term)
    (copied : write.prior ++ [write.entry] <+: (run.cluster.nodes append.recipient).entries) :
    write.prior ++ [write.entry] <+: (after.cluster.nodes append.recipient).entries :=
  (play_reaches _ .initial played).same_writer_append_keeps_prefix queued taken recorded writer term copied

-- The next append can fail at the cut and leave the same final prefix
-- in place for another reopen.
#guard diskLogAt 2 (interruptedFinalAppend ++ [.propose 1 100, .send 1 2 3 1, .failAppend 0 (.suffix 0), .restart 2]) =
  some ([⟨1, 100⟩, ⟨1, 101⟩, ⟨1, 102⟩], 1, 3)

/-- The final record survives a failed append. Reopen sees its new
voters. The old leader needs a successful replay before it can commit. -/
def firstHandoff : List Event :=
  interruptedFinalAppend ++ [.append 0, .count 0, .commit 1, .start 2 .survived, .restart 2, .start 2 .written]

#guard (play firstHandoff).map (fun run => run.wins.map fun win =>
    (win.campaign.candidate, win.campaign.term, win.configuration)) =
    some [(2, 3, .stable [2]), (1, 1, .stable [1])]

#guard (play firstHandoff).bind (fun run => do
    let record ← run.cluster.commits.head?
    let win ← run.wins.head?
    some (record.leader, record.term, record.entries.map Entry.command, win.campaign.votes,
      (run.cluster.nodes 2).entries.map Entry.command)) =
  some (1, 1, [100, 101, 102], [2], [100, 101, 102])

-- An old leader sends a new command before the recipient's self vote.
-- The failed append leaves the final configuration on disk. After the
-- next self vote survives, the old batch arrives in an earlier term.
private def handoffWithOldReplay : List Event :=
  interruptedFinalAppend ++ [.propose 1 100, .send 1 2 3 1, .failAppend 0 (.suffix 0), .restart 2,
    .start 2 .survived, .restart 2, .append 0, .start 2 .written]

#guard (play handoffWithOldReplay).map (fun run =>
    ((run.cluster.nodes 2).entries, (run.cluster.nodes 2).hard.term,
      run.cluster.grants.map fun grant => (grant.voter, grant.term), run.wins.head?.map (·.configuration))) =
  some ([⟨1, 100⟩, ⟨1, 101⟩, ⟨1, 102⟩], 3, [(2, 3), (2, 2), (1, 1)], some (.stable [2]))

example {written voting voted : Run} (played : play interruptedFinalAppend = some written)
    (path : Continues rules written voting) (cast : step rules voting (.start 2 .survived) = some voted)
    (missing : (⟨2, 2, 2⟩ : Grant) ∉ voting.cluster.grants) (granted : (⟨2, 2, 2⟩ : Grant) ∈ voted.cluster.grants)
    {entries : List Entry} (copied : entries <+: (written.cluster.nodes 2).entries)
    (compatible : ∀ atDisk, Reached rules atDisk → Continues rules atDisk voting →
      (⟨2, 2, 2⟩ : Grant) ∉ atDisk.cluster.grants → ∀ append,
      Message.append append ∈ atDisk.cluster.network → append.recipient = 2 →
      (written.cluster.nodes 2).hard.term ≤ append.term → append.term ≤ 2 → AppendFitsPrefix append entries) :
    entries <+: (voted.cluster.nodes 2).entries :=
  (path.keeps_prefix_until_grant (play_reaches _ .initial played) cast missing granted copied compatible).2

-- A failed write does not add a reply. After a successful replay the
-- leader can count the reply even if the follower has since stopped.
private def queuedFinalReply : List Event :=
  interruptedFinalAppend ++ [.append 0, .crash 2]

#guard (play (queuedFinalReply ++ [.count 0])).map (fun run =>
  ((run.cluster.nodes 2).online, (run.cluster.nodes 1).matchIndex 2)) = some (false, 3)

example {run after : Run} (played : play queuedFinalReply = some run)
    (counted : step rules run (.count 0) = some after) :
    ∃ append written, run.cluster.network[0]? = some (.acknowledged append) ∧
      Reached rules written ∧ Continues rules written run ∧
      (written.cluster.nodes append.recipient).hard.term = (run.cluster.nodes append.sender).hard.term ∧
      append.through ≤ (written.cluster.nodes append.recipient).entries.length ∧
      append.through ≤ (after.cluster.nodes append.sender).matchIndex append.recipient := by
  obtain ⟨append, written, selected, reached, later, term, fits, score⟩ :=
    (play_reaches _ .initial played).counted_append_follows_write counted
  exact ⟨append, written, selected, reached, later, term, fits, score ▸ Nat.le_max_right _ _⟩

example {run after : Run} (played : play queuedFinalReply = some run)
    (counted : step rules run (.count 0) = some after) :
    ∃ (append : Append) (written : Run), run.cluster.network[0]? = some (.acknowledged append) ∧
      append.request.entries <+: (run.cluster.nodes append.sender).entries.drop append.request.prevIndex ∧
      append.request.entries.map Entry.term <+:
        ((written.cluster.nodes append.recipient).entries.drop append.request.prevIndex).map Entry.term := by
  obtain ⟨append, written, selected, _, _, sender, follower, _⟩ :=
    (play_reaches _ .initial played).counted_append_covers_both_logs counted
  exact ⟨append, written, selected, sender, follower⟩

-- The final entry survived the failed write. Send a heartbeat at that
-- index after reopen and stop the receiver before counting its reply.
private def queuedFinalHeartbeat : List Event :=
  interruptedFinalAppend ++ [.drop 0, .send 1 2 3 0, .append 0, .crash 2]

#guard (play queuedFinalHeartbeat).bind (fun run => do
    let .acknowledged append ← run.cluster.network[0]? | none
    some (append.through, append.request.entries, append.request.endTerm Entry.term)) = some (3, [], 1)

#guard (play (queuedFinalHeartbeat ++ [.count 0])).map (fun run =>
    ((run.cluster.nodes 2).online, (run.cluster.nodes 1).matchIndex 2)) = some (false, 3)

example {run after : Run} (played : play queuedFinalHeartbeat = some run)
    (counted : step rules run (.count 0) = some after) :
    ∃ (append : Append) (written : Run), run.cluster.network[0]? = some (.acknowledged append) ∧
      termAt Entry.term (run.cluster.nodes append.sender).log append.through = some (append.request.endTerm Entry.term) ∧
      termAt Entry.term (written.cluster.nodes append.recipient).log append.through =
        some (append.request.endTerm Entry.term) := by
  obtain ⟨append, written, selected, _, _, _, _, _, _, _, sender, receiver, _⟩ :=
    (play_reaches _ .initial played).counted_append_covers_both_logs counted
  exact ⟨append, written, selected, sender, receiver⟩

-- Keep the score at index 3 after dropping its reply. A heartbeat at
-- index 2 cannot replace it, and a later local append does not move it.
private def carriedFinalScore : List Event :=
  queuedFinalHeartbeat ++ [.count 0, .drop 0, .drop 0, .restart 2] ++
    ship 1 2 2 0 ++ [.drop 0, .drop 0, .propose 1 100]

#guard (play carriedFinalScore).map (fun run =>
    ((run.cluster.nodes 1).entries.length, (run.cluster.nodes 1).matchIndex 2,
      run.cluster.network.any fun packet => match packet with
        | .acknowledged append => append.through == 3
        | _ => false)) = some (4, 3, false)

example {run : Run} (played : play carriedFinalScore = some run)
    {campaign : Campaign} (active : (run.cluster.nodes 1).campaign = some campaign)
    (score : (run.cluster.nodes 1).matchIndex 2 = 3) :
    ∃ written, Reached rules written ∧
      termAt Entry.term (written.cluster.nodes 2).log 3 = termAt Entry.term (run.cluster.nodes 1).log 3 := by
  have positive : 0 < (run.cluster.nodes 1).matchIndex 2 := score.symm ▸ (by decide : 0 < 3)
  obtain ⟨_, _, written, _, _, _, _, saved, _, _, _, _, _, last, leader, voter, _⟩ :=
    (play_reaches _ .initial played).match_score_follows_reply 1 2 active positive
  rw [last, score] at leader voter
  exact ⟨written, saved, voter.trans leader.symm⟩

example {run : Run} (played : play carriedFinalScore = some run)
    (unique : UniqueWrites run.cluster.proposals) {campaign : Campaign}
    (active : (run.cluster.nodes 1).campaign = some campaign)
    (score : (run.cluster.nodes 1).matchIndex 2 = 3) :
    ∃ written, Reached rules written ∧ Continues rules written run ∧
      (run.cluster.nodes 1).entries.take 3 <+: (written.cluster.nodes 2).entries := by
  have positive : 0 < (run.cluster.nodes 1).matchIndex 2 := score.symm ▸ (by decide : 0 < 3)
  obtain ⟨written, saved, earlier, _, covered⟩ :=
    (play_reaches _ .initial played).match_score_has_prefix unique 1 2 active positive
  exact ⟨written, saved, earlier, score ▸ covered⟩

example {run : Run} (played : play carriedFinalScore = some run)
    {campaign : Campaign} (active : (run.cluster.nodes 1).campaign = some campaign)
    (localEntry : (run.cluster.nodes 1).entries[3]? = some ⟨1, 100⟩)
    (term : (run.cluster.nodes 1).hard.term = 1) :
    ∃ write ∈ run.cluster.proposals, write.leader = 1 ∧ write.prior.length = 3 ∧ write.entry = ⟨1, 100⟩ :=
  (play_reaches _ .initial played).live_term_entry_is_local 1 active localEntry term.symm

-- The old leader can still commit the final configuration with the
-- new voter's saved score. Its next entry has not reached that voter.
#guard (play (carriedFinalScore ++ [.commit 1])).bind (fun run => do
    let record ← run.cluster.commits.head?
    some (record.leader, record.term, record.index, record.entries.map Entry.command)) =
  some (1, 1, 3, [100, 101, 102])

#guard (play (carriedFinalScore ++ [.commit 1])).bind (fun run => do
    let record ← run.cluster.commits.head?
    let voters := rules.membership { entries := record.entries }
    some (voters.index, voters.configuration, (run.cluster.nodes 1).entries.length)) =
  some (3, .stable [2], 4)

example {run : Run} (played : play (carriedFinalScore ++ [.commit 1]) = some run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) :
    ∃ before : Run, Reached rules before ∧
      replicated (rules.membership { entries := record.entries }).configuration
        ((before.cluster.nodes record.leader).commitMatches record.leader) record.index = true := by
  obtain ⟨before, _, reached, _, _, choice⟩ := (play_reaches _ .initial played).commit_has_quorum recorded
  exact ⟨before, reached, choice.prefix_quorum reached⟩

example {run : Run} (played : play (carriedFinalScore ++ [.commit 1]) = some run)
    (unique : UniqueWrites run.cluster.proposals) {record : CommitRecord}
    (recorded : record ∈ run.cluster.commits) :
    ∃ before after, Reached rules before ∧ Continues rules after run ∧
      step rules before (.commit record.leader) = some after ∧ CommitChoice rules before record ∧
      ∀ voter, record.index ≤ (before.cluster.nodes record.leader).commitMatches record.leader voter →
        CommitCopy rules before record voter :=
  (play_reaches _ .initial played).commit_prefix_has_quorum unique recorded

/-- With both changed voters offline, the third set can still order a
command. It was elected from the final configuration on its disk. -/
def secondHandoff : List Event :=
  firstHandoff ++ [.propose 2 100, .commit 2] ++ ship 2 3 0 4 ++
    [.configure 2 103 (.start [3])] ++ ship 2 3 4 1 ++ [.commit 2, .configure 2 104 .finish] ++
    ship 2 3 5 1 ++ [.commit 2, .crash 1, .crash 2, .crash 3, .restart 3,
      .start 3 .written, .propose 3 100, .commit 3, .propose 3 301, .commit 3]

#guard (play secondHandoff).map (fun run => (run.wins.map fun win =>
    (win.campaign.candidate, win.configuration), (run.cluster.nodes 3).committed)) =
    some ([(3, .stable [3]), (2, .stable [2]), (1, .stable [1])], 8)

example {run : Run} (played : play secondHandoff = some run) {campaign : Campaign}
    (active : (run.cluster.nodes 3).campaign = some campaign)
    (electedHere : elected (run.startingVoters 3) campaign = true)
    (ready : ∃ record ∈ run.cluster.commits, record.term = campaign.term)
    (noHigher : ∀ win ∈ run.wins, win.campaign.term ≤ campaign.term)
    {prior : CommitRecord} (recorded : prior ∈ run.cluster.commits) :
    prior.entries.length ≤ (run.cluster.nodes 3).committed :=
  (play_reaches _ .initial played).read_floor_without_higher_win 3 active electedHere ready noHigher recorded

private def afterWriteInvocation : List Event := [.propose 3 302, .commit 3]

#guard (play (secondHandoff ++ afterWriteInvocation)).map (fun run =>
    ((run.cluster.nodes 3).committed, (run.cluster.nodes 3).entries[8]?.map Entry.command)) = some (9, some 302)

example {invocation response : Run} (invoked : play secondHandoff = some invocation)
    (responded : afterWriteInvocation.foldlM (step rules) invocation = some response)
    {write : Proposal} (fresh : write ∉ invocation.cluster.proposals) (submitted : write ∈ response.cluster.proposals)
    {record prior : CommitRecord} (recorded : record ∈ response.cluster.commits)
    (committed : record.entries[write.prior.length]? = some write.entry) (earlier : prior ∈ invocation.cluster.commits) :
    prior.entries.length < write.prior.length + 1 := by
  have later := play_continues afterWriteInvocation .here responded
  exact Nat.lt_succ_of_le (later.new_proposal_after_invocation (play_reaches _ .initial invoked)
    fresh submitted recorded committed earlier)

-- The middle voter's first self vote survives the failed write. The
-- ledger accounts for it even though that ballot never ran.
#guard (play secondHandoff).map (fun run => run.cluster.grants.map fun grant => (grant.voter, grant.term)) =
  some [(3, 4), (2, 3), (2, 2), (1, 1)]

example {run : Run} (played : play secondHandoff = some run) {a b : Proposal}
    (first : a ∈ run.cluster.proposals) (second : b ∈ run.cluster.proposals)
    (writer : a.leader = b.leader) (term : a.entry.term = b.entry.term) (index : a.prior.length = b.prior.length) :
    a = b :=
  (play_reaches secondHandoff .initial played).writes_same_writer_term_index first second writer term index

example {run : Run} (played : play secondHandoff = some run) {write : Proposal}
    (recorded : write ∈ run.cluster.proposals) :
    ∃ voters campaign, campaign.candidate = write.leader ∧ campaign.term = write.entry.term ∧
      elected voters campaign = true ∧ GrantHistory.Supported run.cluster.grants campaign :=
  (play_reaches secondHandoff .initial played).write_has_leader recorded

example {run : Run} (played : play secondHandoff = some run) (peer : Peer) :
    (run.cluster.nodes peer).HasDiskTip :=
  (play_reaches secondHandoff .initial played).disk_tip peer

example {run : Run} (played : play secondHandoff = some run) (peer : Peer) :
    OrderedTerms (run.cluster.nodes peer).hard.term (run.cluster.nodes peer).entries :=
  (play_reaches secondHandoff .initial played).disk_terms peer

example {run : Run} (played : play secondHandoff = some run) {append : Append}
    (queued : Message.append append ∈ run.cluster.network) :
    ∃ voters campaign, append.sender = campaign.candidate ∧ append.term = campaign.term ∧
      elected voters campaign = true ∧ GrantHistory.Supported run.cluster.grants campaign := by
  obtain ⟨_, _, voters, campaign, _, _, _, leader, term, quorum, votes⟩ :=
    (play_reaches secondHandoff .initial played).queued_append_has_leader queued
  exact ⟨voters, campaign, leader, term, quorum, votes⟩

example {run : Run} (played : play secondHandoff = some run) {append : Append}
    (queued : Message.append append ∈ run.cluster.network)
    (term : (run.cluster.nodes append.sender).hard.term = append.term)
    (active : (run.cluster.nodes append.sender).campaign.isSome = true) :
    append.through ≤ (run.cluster.nodes append.sender).entries.length := by
  obtain ⟨_, _, _, grew, fits, _⟩ :=
    (play_reaches secondHandoff .initial played).queued_append_in_live_log queued term active
  exact Nat.le_trans fits grew.length_le

example {run : Run} (played : play secondHandoff = some run) {win : Win} (recorded : win ∈ run.wins) :
    ∃ before started, Reached rules before ∧ Continues rules started run ∧
      step rules before (.start win.campaign.candidate .written) = some started ∧
      win.configuration = (rules.membership (before.cluster.nodes win.campaign.candidate)).configuration ∧
      win.entries = (before.cluster.nodes win.campaign.candidate).entries ∧
      (started.cluster.nodes win.campaign.candidate).hard.term = win.campaign.term :=
  (play_reaches secondHandoff .initial played).winner_start recorded

example {run : Run} (played : play secondHandoff = some run) {record : CommitRecord}
    (recorded : record ∈ run.cluster.commits) :
    ∃ before after, Reached rules before ∧ Continues rules after run ∧
      step rules before (.commit record.leader) = some after ∧ CommitChoice rules before record :=
  (play_reaches secondHandoff .initial played).commit_has_quorum recorded

example {run : Run} (played : play secondHandoff = some run) : GrantHistory.Ledger run.cluster :=
  (play_reaches secondHandoff .initial played).grant_ledger

example {run : Run} (played : play secondHandoff = some run) {peer : Peer} {campaign : Campaign}
    (active : (run.cluster.nodes peer).campaign = some campaign) :
    campaign.term = (run.cluster.nodes peer).hard.term :=
  (play_reaches secondHandoff .initial played).ballots_at_term peer campaign active

example {run : Run} (played : play secondHandoff = some run) {win : Win} (recorded : win ∈ run.wins) :
    elected win.configuration win.campaign = true ∧ GrantHistory.Supported run.cluster.grants win.campaign :=
  (play_reaches secondHandoff .initial played).winning_quorum recorded

example {run : Run} (played : play secondHandoff = some run) {win : Win} (won : win ∈ run.wins)
    {record : CommitRecord} (committed : record ∈ run.cluster.commits) (older : record.term < win.campaign.term) :
    record.entries <+: win.entries :=
  (play_reaches secondHandoff .initial played).safe_history.leader_complete win won record committed older

example {run : Run} (played : play jointWinnerWrite = some run) {a b : Win}
    (first : a ∈ run.wins) (second : b ∈ run.wins) (term : a.campaign.term = b.campaign.term) :
    a.campaign.candidate = b.campaign.candidate :=
  (play_reaches jointWinnerWrite .initial played).safe_history.election_agrees a first b second term

-- The final write reaches voter 2 before voter 1 counts its reply.
-- Voter 2 wins from the new configuration while voter 1 can still commit.
private def beforeOldCommit : List Event :=
  firstJoint ++ [.configure 1 102 .finish, .send 1 2 2 1, .append 0, .start 2 .written]

private def winBeforeOldCommit : List Event := beforeOldCommit ++ [.count 0, .commit 1]

#guard (play beforeOldCommit).bind (fun run => do
    let win ← run.wins.head?
    let record ← run.cluster.commits.head?
    some (win.campaign.term, record.term, record.index)) = some (2, 1, 2)

#guard (play winBeforeOldCommit).bind (fun run => do
    let win ← run.wins.head?
    let record ← run.cluster.commits.head?
    some (win.campaign.term, record.term, record.index, win.entries.map Entry.command)) = some (2, 1, 3, [100, 101, 102])

example {run : Run} (played : play winBeforeOldCommit = some run) {win : Win} (won : win ∈ run.wins)
    {record : CommitRecord} (committed : record ∈ run.cluster.commits) (older : record.term < win.campaign.term) :
    record.entries <+: win.entries :=
  (play_reaches winBeforeOldCommit .initial played).safe_history.leader_complete win won record committed older

#guard (play (beforeOldCommit ++ [.send 1 2 3 0, .append 0])).map (fun run =>
    ((rules.membership (run.cluster.nodes 1)).configuration, (run.cluster.nodes 2).hard.term,
      run.cluster.network[0]?.any (fun | .acknowledged _ => true | _ => false))) = some (.stable [2], 2, false)

example {run : Run} (played : play beforeOldCommit = some run) {campaign : Campaign}
    (active : (run.cluster.nodes 1).campaign = some campaign)
    (electedHere : elected (run.startingVoters 1) campaign = true)
    (ready : ∃ record ∈ run.cluster.commits, record.term = campaign.term)
    (contacts : Peer → Bool) (quorum : hasQuorum (rules.membership (run.cluster.nodes 1)).configuration contacts = true)
    (fresh : ∀ voter, contacts voter = true → ∃ written, Continues rules run written ∧
      (written.cluster.nodes voter).hard.term = campaign.term) {win : Win} (won : win ∈ run.wins)
    (higher : campaign.term < win.campaign.term) : False :=
  UInt64.not_le.mpr higher ((play_reaches _ .initial played).read_contacts_exclude_higher_win
    1 active electedHere ready contacts quorum fresh win won)

end QuorumKit.Raft.History.Changing.Examples
