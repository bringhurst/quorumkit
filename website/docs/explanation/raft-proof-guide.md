# Raft papers and proof guide

Start with Ongaro and Ousterhout's [Raft paper][raft] (USENIX ATC 2014).
Figure 2 is the rule sheet for a single server. Read §5.4 for the argument
that a new leader has the committed entries. Read §6 for configuration
changes and §7 for snapshots. Ongaro's [thesis][thesis] (Stanford, 2014)
gives the longer treatment. The [Raft TLA+ model][tla] is a companion
specification. The Lean code implements local decisions that the runtime
uses to drive the protocol.

## Read the cluster proofs

Start at [`ClusterHistory.lean`][cluster-history]. The model and the
main proofs sit together in `ClusterHistory/`.

| File | What to look for | Paper |
| --- | --- | --- |
| [`Model.lean`][cluster-model] | Run elections and replication with fixed voters, disk state, crashes, and a message queue. | Raft Figure 2 |
| [`ElectionSafety.lean`][election-safety] | Follow disk votes to a single winner per term. | Raft §5.2 |
| [`LogMatching.lean`][log-matching] | Show that logs agree through an entry they share at the same term and index. | Raft §5.3 |
| [`DurableMatches.lean`][durable-matches] | Tie each match a leader counts to a follower's write of that prefix. | Raft Figure 2, §5.3 |
| [`Commit.lean`][cluster-commit] | Show that each leader commit has a majority of disk writes of the chosen prefix. | Raft §5.4.2 |
| [`LeaderCompleteness.lean`][leader-completeness] | Show that a later leader has the committed prefix when it wins. | Raft §5.4.3 |
| [`StateMachineSafety.lean`][state-machine-safety] | Apply and replay consume the same committed sequence and compute the same state at each index. | Raft Figure 3 |

`Model/` gives the facts from a [cluster step][step-facts]. It follows
[votes][vote-history] from disk to campaigns and relates the term-only
[log edit][log-transitions] to full commands.
`Log/` connects writes to [elections][write-leadership], shows that a term
and index identify [one write][write-indexes], and follows that write's
[prefix][provenance] through [log repair][merge-prefix].
`Replication/` traces [requests][append-source] back to the sender and
[replies][acknowledgment] back to disk writes.

## Read the local rules

| Start here | What to look for | Paper |
| --- | --- | --- |
| [`Vote.lean`][vote], [`Election.lean`][election] | Compare the candidate's last log term, then its last index. Record one vote per term. An election quorum shares a voter with any other election quorum for the same configuration. | Raft Figure 2, §5.2, §5.4.1 |
| [`Append.lean`][append], [`Log.lean`][log], [`Follower.lean`][follower] | Check the entry before the append. Preserve the committed prefix and count only the part of the log covered by the request toward follower commit. A rejected append can still carry a higher term. | Raft Figure 2, §5.3 |
| [`Edit.lean`][edit], [`Window.lean`][window] | The host can apply a pair of counts to storage and can omit a known prefix from the log view. The proofs relate both decisions to the reference merge. | QuorumKit representation of Raft Figure 2 |
| [`Commit.lean`][commit] | An index advances commit when it names an entry from the leader's term and a quorum has matched it. Earlier entries commit with that entry. | Raft §5.4.2, Figure 8 |
| [`Quorum.lean`][quorum], [`Membership.lean`][membership] | Catch up added voters, enter joint consensus with two majorities, and commit the joint entry before writing the final configuration. | Raft §6, thesis §4.2.1 and §4.3 |
| [`Replica.lean`][replica] | Track pre-vote rounds, act on term changes, change the active quorum, and step down after losing contact or after a committed configuration removes the leader. | Raft Figure 2 and §6, thesis §4.2.2, §6.2, §9.6 |
| [`Snapshot.lean`][snapshot] | Check that a snapshot advances commit. Use the term at its last index to decide whether the local suffix can stay. | Raft §7, Figure 13, thesis Chapter 5 |

## Follow the protocol

### Follow an election across a cluster

An election chooses the replica that can order commands in a term. A
candidate votes for itself and collects a majority. Two majorities share
a voter. To rule out two winners in one term, the proof has to show that
the shared voter made the same choice in both campaigns. Looking at its
current disk vote alone may be too late. The replica may already be in
another term while its old replies are still in the network.

The executable model starts with empty logs and one fixed voter list.
It calls `startElection` for a self vote, `step` for a remote vote, and
`recordGrant` to count a reply. A positive reply enters the network in
the same step as the durable vote. Crash and restart leave the term,
vote, and command log on disk. A queued message can arrive in any order,
arrive again, or be dropped. The model assumes crash faults and stable
peer identity. It leaves out denied replies and pre-vote. The application
model adds apply and replay on top of these consensus steps. The native
library uses the local transition rules.
The model is built and checked with `./test.sh`.

`one_candidate_per_vote` shows that any two grants in the history from
the same voter and term name one candidate. `election_safety` proves that
any two winners in the history for one term name the same replica. It
uses the grant that the two majority quorums share. The winner history
lets the theorem compare elections even after the replicas have moved
on to other campaigns.

[Grants.lean][grants] separates the disk vote and reply history from the
quorum check. `record_supported` traces counted votes back to grants
for either stable or joint voters. `same_candidate` uses the grant from
one common voter. The election proof must still find that voter.

[VoteHistory.lean][vote-history] keeps a ledger that ties queued grants
and live ballots to durable votes. The ledger has no voter list. The
fixed-voter proof checks winning quorums separately. `Ledger.deliverVote`
keeps the ledger valid when the write syncs or the voter stops on a
write error. `Run.request_keeps_ledger` uses this rule after checking the
receiver's current voter list. `Run.reply_keeps_ledger` counts a grant
from the queue on the candidate's original ballot. A replay can count
only a grant that the ledger already knows. `Run.start_keeps_ledger`
records a self vote if the new term and vote reach disk. A failed write
ends the local ballot and sends no requests, even if the pair survives.
`Changing.Reached.grant_ledger` carries these facts through every step of
the changing-voter model. Appends and membership writes can change the
log seen by a later election. They cannot let a replica vote for two
candidates in one term. The ledger shows where a ballot's votes came
from. Comparing two winning ballots still requires a shared voter.

`Run.started_win_source` traces a self win to the voters and log on the
candidate's disk before the new term. `Run.reply_win_source` traces a
win on a remote vote to the starting voters and the candidate's log
when it counted that grant. Both rules record the quorum check and tie
the counted votes to the ledger. `Changing.Reached.winning_quorum`
keeps that link for past winners as replicas change terms, stop or
reopen. `Changing.Reached.same_candidate_on_side` compares past winners
in the same term if both configurations require a majority of the
same voter list. Showing when reachable configurations share such a
list is a separate step.

[ReplicaBallot.lean][replica-ballot] connects the grant history to
`receiveVoteReply`. If the host pairs a positive reply with the voter's
grant to that candidate in that term, the result counts only recorded
votes. The ballot keeps the voters from the start of the campaign even
after the replica becomes leader. Later membership entries change the
voters for commit.

[CampaignWrite.lean][campaign-write] starts that ballot from the voters
read from disk. The first grant is the synced self vote. A failed write
can leave the old term or the new term and vote. Neither result can
start a campaign or act as leader.

`delivered_grant_was_synced` ties each new vote message to the request
that selected the term and candidate on disk. The request must pass the
log tip comparison at the voter. A failed write adds no message. `receive_published_grant` counts a message from this storage
model in the replica ballot. The transport still has to route it back
to the candidate that made the request.

[VoteFlights.lean][vote-flights] models the vote request kept with an
outbound ticket. A completion removes its ticket and cannot use it a
second time. `receive_ticketed_grant` connects that request to the
synced grant. `CampaignWrite.voteFlights` queues one request for each
remote voter in the recovered ballot. `Run.started_request_source`
shows that a new request in the changing-voter model carries the log
tip from before the self vote. The vote changes the term and leaves
the log intact. `Changing.Reached.request_trace` finds the synced start
for any request still in the queue, even after the candidate has
stopped or changed terms. `Changing.Reached.new_grant_compares_campaign_tip`
relates a new grant to two points in the run: the candidate's disk tip
when it started and the voter's disk tip when it answered. A delayed
request carries the first tip even if the candidate's log has changed.
`Changing.step_vote_keeps_disk_log` shows that starting a campaign,
writing a vote, and counting a reply leave the log records and their
tip in place. The same holds when a vote write fails and stops a replica.
`Changing.step_local_write_keeps_disk_tip` covers new log records. The
tip advances for a proposal or configuration record that reaches disk.
On a failed configuration write it points to the last surviving record.
`Changing.Reached.disk_tip` carries the same property across the whole
run, including delayed appends, interrupted suffix writes, and reopen.
`Changing.Reached.new_grant_compares_records` uses this property to show
that a voter grants only if the candidate's campaign log is at least as
current as the voter's log at delivery. The comparison uses the last
record's term first, then the length. `Changing.Reached.grant_trace`
finds the synced delivery for a queued grant. A delayed reply still
refers to the two logs that were compared at delivery.
`Changing.Reached.remote_grant_compares_records` follows a remote vote
in the disk ledger back to the logs it compared. This link remains
when the request leaves the queue and when a failed write leaves the
vote on disk without a reply.
`Changing.Reached.remote_grant_compares_waiting_log` identifies the
candidate's side of that comparison with the log it still has when it
counts replies. The request's synced self vote rules out a second start
in the same term.
`Changing.Reached.reply_win_compares_records` follows the reply that
completes a quorum back to those two logs. The last voter joins the
winning ballot in its term. `Changing.Continues.later_start_raises_term`
uses the recorded self vote to show that a later campaign by that replica
must start in a higher term. Crashes and voter changes cannot reuse the
first campaign's term. `Changing.Reached.request_has_self_vote` and
`Changing.Reached.grant_has_self_vote` carry this link through queued
requests and replies. The candidate's disk still records the self vote
in that term or has advanced past it. `Changing.Reached.ballots_at_term`
shows that every live ballot still uses the term on its own disk. Log
writes, replication, loss and reopen preserve this rule.
`Changing.Reached.disk_terms` shows that terms are ordered on disk and
that a replica has reached every term it stores. With the synced term
increase at campaign start, `Changing.Reached.request_uses_earlier_records`
shows why the log named by a vote request contains only earlier terms.
`Changing.Reached.queued_append_has_leader` follows an append back to the
log and winning ballot at send time. The vote ledger still supports
that ballot after loss, replay or a change of leaders.
`Changing.Continues.progress` shows that the durable term never decreases.
A campaign still live in the same term keeps its log through each step.
`Changing.Reached.writes_same_writer_term_index` shows that one replica
cannot write two records at the same index in one term.
`Changing.Reached.write_has_winner` traces each original write to
its recorded win. The log at that win is a prefix of the log before the
write. `Changing.Reached.writes_unique_in_term` turns agreement between
winners into one original write per index in that term. The trace covers
configuration records that survive a failed sync.

`Changing.Reached.configuration_write_drained` finds the
plan for a configuration entry and the writer's commit index at the
write. The old log fits within that index. Reopening drops the local
commit index. The write stays in the history.
`Changing.Reached.disk_entry_origin` and
`Changing.Reached.queued_entry_origin` link records on disk and in
append requests to original writes with the same index, term and command.
An interrupted append can copy records without sending a reply. A queued
request can outlive its sender's ballot. Comparing writes from different
replicas still needs election safety.

`Changing.Reached.queued_append_compares_writer_prefix` compares a send
and a write by the same leader in the same term. A send before the write
names an earlier part of the prefix. A send after it includes the write.
`Changing.Reached.same_writer_append_keeps_prefix` and
`Changing.Reached.failed_same_writer_append_keeps_prefix` keep a copy
on a follower through either kind of replay, including a cut during a
failed write. These results do not need original-write uniqueness.

`Changing.Reached.queued_append_in_live_log` places the sent batch in
the current log while the same campaign remains live.
`Changing.Reached.queued_acknowledgment_follows_write` traces a reply
back to the follower that accepted the append. The follower's log at
that step covers the batch's terms at the indices named in the request.
A failed write can leave records on disk without adding a reply.
`Changing.Reached.counted_append_follows_write` relates the leader's
updated match index to the end of the batch and a follower write in the
same term. The follower can have crashed or changed its log since then.
`Changing.Reached.counted_append_covers_both_logs` finds the records in
that batch on the leader at counting time and its terms on the follower
at write time. It also gives the same term at the last matched index on
both logs. For a heartbeat this is the previous index from the request.
`Changing.Reached.match_score_follows_reply` traces a live ballot's
positive score to the reply that set it. Dropping the reply, counting
an older index, or extending the leader's log leaves that match in
place. The term at the score's index still agrees with the follower's
log at acceptance.

`Changing.Reached.log_matching_of_unique_writes` compares full prefixes
when each term and offset names one original write. This includes
prefixes that survive interrupted appends. Both the fixed and changing
voter proofs use `Node.accepted_batch` for the receiver edit.
`Changing.Reached.match_score_has_prefix` uses this same premise to find
a durable copy of the matched prefix, even if the follower has changed
its log since acceptance. Establishing original-write uniqueness across
leaders with different voters is still open.

Under that same premise, `Changing.Reached.node_commit_has_prefix`
traces a replica's known commit to a leader commit with the same
commands. A queued append carries the sender's commit at send time.
A follower can learn it after reopen if the append still matches.
`Changing.Reached.learned_commit_term` shows that the whole leader
commit came from a term no newer than the receiver's durable term.
`Changing.Reached.configuration_write_after_commit` traces a nonempty
log before a voter change to a commit in or before the writer's term.
`Changing.Reached.disk_voters_from_commit` starts at the configuration
recovered from disk and traces its write and prior prefix. The replica
need not have learned the commit itself.

`Changing.Reached.commit_has_quorum` finds the step that advanced commit
and the entry in the leader's term at the end of that prefix.
`Changing.CommitChoice.original_write` finds the local write for that
entry. The latest configuration on disk decides which scores count.
`Changing.CommitChoice.voters_in_prefix` shows that this configuration
is already in the prefix the leader chose to commit. A later
configuration write would have needed the leader to drain through that
index first.

Given original-write uniqueness,
`Changing.Reached.commit_prefix_has_quorum` finds a durable copy of the
chosen prefix for every voter whose score counted. The leader's own
copy comes from its log at the advance. A follower's copy comes from
its log when it acknowledged the write.

`Changing.CommitChoice.shared_voter` finds a voter that wrote this
prefix and later granted a vote to a winner. It needs the commit and
the later election to require a majority of the same voter list.

`Changing.Continues.keeps_prefix_until_grant` carries a disk prefix to
the actual vote if intervening appends come from compatible logs.
The voter term limits which requests could have edited the disk.
A failed self vote or remote vote can write the term and vote without
changing the log. `Changing.CommitChoice.shared_voter_keeps_prefix`
uses this result on a voter from both majorities. It checks appends
from the commit term through the election term while the voter has yet
to grant.

`Changing.CommitChoice.winner_covers_prefix_on_side` traces those sends
back to their wins. Sends in the commit term come from the original
writer. Later sends extend logs from wins that already cover the commit.
In the election term that win must precede the shared vote. Under these
conditions and original-write uniqueness, the later winner's log has
the commit.

`Changing.Continues.wins_suffix` keeps the order in which wins were
recorded. `Changing.CommitChoice.term_covers_prefix_on_sides` uses the
oldest win in the election term that could lack the commit. Wins in
that term before its shared vote already have the prefix. The common
majority side is still a premise.

`Changing.CommitChoice.voters_from_commit` locates the authorizing
configuration write inside the chosen prefix. The commit that drained
that write's prior log was already recorded at the commit choice.
`Changing.CommitChoice.side_after_prior_commits` uses those earlier
records to pick a majority side at a common prefix. If the configuration
writer made the source commit in its current term, that commit ends at
the drained log. `Changing.DrainingCommit.same_writer_term` gives the
exact prefix in this case.

`Changing.VotersFromCommit.common_side` compares two logs at their
longest common prefix. If one log has a configuration write the other
lacks, the other log must include the prefix that was drained before
that write. Under this condition both quorums need the same majority
side. `Changing.Reached.same_candidate_with_earlier_commits` uses the
same cut for elections in one term. Once both winning logs have the
earlier commits, the shared voter can grant only one candidate.

`Changing.CommitChoice.common_side_for_later_win` checks both drains
when the later winner lacks the chosen commit. The commit's writer
already knew any prefix that it committed earlier in the same term.
An intervening winner must have the chosen commit before it can write
a later change. These comparisons reduce the shared side to agreement
in the commit term and coverage of preceding commits.

`Changing.Reached.grant_compares_winner` connects each counted grant
at its disk write to the log recorded with the win. A self vote uses
the same disk log on both sides of the comparison.
`Changing.Reached.winner_covers_matched_write` uses that comparison to
recover a prefix still present at the voter. The winner's tip comes
from the same writer in the entry's term or from an intervening term
whose writer already had the prefix. This uses original-write
uniqueness and one writer in the entry's term.

`Changing.Reached.winner_start` finds the synced start of a recorded
winner. The winner's voters and records come from that start. Counting
votes can change the ballot's tally, and a disk edit that would change
the candidate's log ends the ballot first. `Changing.Reached.winner_voters_from_commit`
traces the configuration at that start. A starting log contains entries
from older terms only. `Changing.Reached.live_term_entry_is_local`
finds the local write for an entry in a live ballot's term.
`Changing.Continues.commit_prefix_in_campaign` shows that a live
ballot still knows the prefix it had learned earlier in its term.
`Changing.Reached.own_commit_in_live_campaign` follows the writer's
commit from the step that recorded it to that ballot.

`Changing.Reached.safe_history` proves election safety and leader
completeness for the changing-voter history. It also proves original
writes are unique at each term and index. A write uses a winner already
recorded before that step. Agreement among those winners preserves
write uniqueness for the new history.

Within that history, the proof checks terms in order. It picks the
first missing commit by term and prefix length. A quorum side from
the drained logs and a grant at the shared voter force that commit
into the later winner's starting log. With all earlier commits present,
two winners in the same term can only name one candidate.

`Changing.Reached.commit_prefixes_compare` shows that the two records
agree through the shorter commit. `Changing.Reached.disk_commits_agree`
traces a learned commit index back to those records. Replicas agree
through the index they both know, including after reopen and replay.

[ChangingApplication.lean][changing-apply] records ordered apply after
the replica learns commit. A stop clears the local cursor. The history
keeps earlier apply records. `Changing.AppliedRun.Reached.apply_records_agree`
proves that apply and replay at an index see the same entry across voter
changes. `Changing.AppliedRun.Reached.capture_prefix` finds a committed
prefix through the current cursor. Every slot in it has an apply record.
This model stops at the entry passed to apply.

`Changing.AppliedRun.Reached.reopen_captured_image` follows a local
capture through publication and reopen. The apply cursor may lag
behind commit. The image and the remaining suffix reconstruct the
log, including voter records after the image. Recovery reads the
suffix from the new base, which can serve as the base of a later cut.
`SnapshotRecovery.Published.plan_after_reopen` compares an append on
that suffix with the same append on the expanded log. For a request
whose previous index reaches the image, both plans make the same
commit decision. The expanded plan counts the image entries in its
keep count. `SnapshotRecovery.Published.append_cut_after_reopen`
rebuilds the expanded log after an interrupted append. The image
prefix and commits in the old suffix survive the cut.

`Changing.Continues.stop_after_append_apply_failure` accounts for a
synced append whose application then fails. A delivery, immediate loss
of its acknowledgment, and crash leave the same log on disk. No step
counts the acknowledgment. The native driver withholds the reply and
stops. Reopen must rebuild the application before replay.

`Changing.AppliedRun.Reached.restore_matches_replay` reaches an image
cursor by ordinary ordered apply in the projected Raft history. Each
slot through that cursor has a logical apply record for the image entry.
`Changing.AppliedRun.Reached.install_and_replay_image` joins that result
with publication and recovery. Later apply starts after the image index
in the same history. `Changing.Reached.replay_after_image` shows that
applying the later committed suffix yields the same state as full
replay when loading restored the state at the image index. The host
owns the decoder and the deterministic apply function.

`Changing.Continues.reopen_image_from_queue` uses the matching logical
append to restore commit at the image index after a stop. The disk
entries stay the same and the comparison leaves no new reply in the
queue. Reopen reads the published image from disk.

`Changing.Continues.new_proposal_after_invocation` puts a new committed
write past every prefix committed when the caller invoked it.
`Changing.AppliedRun.Reached.completed_proposal_after_invocation` carries
that order to the apply cursor at a successful callback.

`Changing.Reached.read_floor_without_higher_win` compares the live
leader's commit index with every prior commit. It requires a commit in
the leader's term and no recorded win in a higher term.
`Changing.Reached.read_contacts_exclude_higher_win` rules out a higher
win if a quorum has the reader's term on disk in the read interval.
The lowest higher win shares a majority side with the reader. A voter
in both quorums could not go back to the reader's term.
`Changing.Reached.fresh_read_floor` uses sends, writes, and counted
replies behind the tickets to find those terms. The serving replica
has to apply through that index.
`Changing.AppliedRun.Reached.fresh_read_point` places that observed
prefix in the caller's interval. It uses the caller's invocation or
the first commit through the observed index. The host reads the value
from that applied cursor.
`Changing.execute_client_schedule` replays observed values and all
committed writes in one sequence. Barriers and voter entries still take
log slots. They do not change the application value.
`Changing.Reached.scheduled_write_origin` finds the original proposal for
any scheduled write, including one whose caller never heard back. Its term
and index name a single proposal in the history.
`Changing.Continues.committed_write_in_schedule` puts the write after the
invocation prefix. `Changing.AppliedRun.Reached.completed_write_in_schedule`
uses the applied proposal at a successful callback to place the same write
in the schedule and show its index is covered at reply time.

`Changing.client_schedule_real_time` orders a reply before a later
invocation. A new write uses a later slot. Reads of the same slot use
invocation order.

`Changing.checked_local_read` projects the driver fence check. The
applied barrier proves there is a commit in the leader's term. The
native configuration index can point to the snapshot base. Both
views recover their voters from the common prefix through that index.
The worker pairs replies with their tickets and reads the applied value.
The successful check puts that value in `ReadInHistory`. A later
schedule can replay it alongside writes and other reads.

`Changing.AppliedRun.Reached.completed_proposal` ties the apply cursor
and a matching term at the caller's index to the original write and its
commit. The host must still bind that proposal to the caller's request.

`receive_first_campaign_grant` traces the first remote vote through this
queue and the synced grant.
The host must carry each ticket with the matching RPC. Pre-votes do not
make durable grants.

`grant_follows_comparison` identifies the candidate's log at campaign
start and the voter's log when it writes the vote. The grant means the
candidate had a newer last term or at least as many entries in the case
of equal last terms. The result still holds after both messages leave
the queue. The self vote compares the candidate's log with itself.

`disk_terms` shows that the entries on disk are in term order. No entry
has a term newer than the replica's durable term. A leader adds its own
term, and an append splices an ordered slice after a matching term. This
lets `ComparedGrant.log_floor` use any entry in the voter's log. The
candidate's tip has a newer term than that entry, or the same term and
an index at least as large. `ComparedGrant.tip_before_election` shows
that the candidate's tip came from a term before this election.

### Follow an append

`appendLog_preserves_term_order` shows that an accepted append keeps
log terms in nondecreasing order from the snapshot boundary. It assumes
an ordered local log and an ordered batch starting at the request's
previous term. The merge checks that term before splicing. The native
receiver checks the order of the incoming entries before asking Lean
for the edit.

`disk_tip` shows that the last term and index used for voting describe
what is on disk. An edit with no new entries leaves the old tip. A suffix
replacement ends at the last entry in the request. That index fit on the
sender's disk when it queued the request, so it cannot wrap at the
receiver. A crash leaves the tip and the entries together.

In the cluster model, a leader stamps a command with its term and sends
copies of its log entries to followers. `planAppend_map_terms` shows that
passing only the terms to the edit planner gives the same counts as
planning over whole entries. `Node.receiveAppend_merges_entries` uses
those counts to connect an accepted append to the reference merge over
commands. The election theorem still holds when these writes and message
deliveries occur between votes.

`replica_entry_was_proposed` and `packet_entry_was_proposed` trace each
command to a leader proposal with the same term and log index. The proof
uses the copy in the network message, which can outlive both the sender's
term and the entry in its log. A rejected append leaves its receiver's
entries in place. A successful append keeps old entries or copies new
ones at the indexes the leader gave them.

`proposal_has_elected_writer` ties every proposal to a winning campaign.
`proposals_same_term_index` shows that each term and index name one
original write. The proof uses election safety to identify the writer.
A leader writes after its log tip. It must leave the campaign to receive
a log edit and start in a higher term to lead again.
`proposals_same_term_prefix` shows that successive proposals from one
term extend each other's prefixes in index order. At the same index
there is just one original write and one command.

`log_matching` also shows that the two replicas agree on every command
through that index. Each original write records the prefix the leader
had before writing the entry. When an append finds a matching previous
term, both prefixes through that index come from the same write. The
receiver can keep its log or repair it with a prefix of the sender's log
at send time. Both choices preserve the link to the original writes.
`append_keeps_comparable_prefix` shows that a request from a log that
agrees with a prefix cannot erase it. A short batch just matches the
entries it covers. A longer batch keeps or copies the whole prefix.
The result makes no assumption about what commit index the receiver
still knows after restart. `same_term_append_keeps_proposal` applies this
rule to replays from the leader that originally wrote the prefix. Its
log at send time was either an initial part of the written prefix or an
extension of it.

`acknowledgment_follows_write` ties a queued reply to a step on the same
history that accepted the request. `accepted_append_covers_prefix` shows
that the receiver had the sender's exact prefix through the acknowledged
index in that step. An empty batch confirms the prefix through the
previous index. A delayed reply describes the disk at acceptance time.

`append_follows_send` finds the earlier leader log behind a request.
`campaign_grows_prefix` shows that the leader keeps that prefix while
its campaign stays live. `acknowledgment_matches_live_leader` connects
these steps: a follower that sent a reply in the live leader's term had
the leader's current prefix through the reply's index when it wrote the
log. The model accepts a reply only at an online leader in that term.
The leader records the highest matched index per peer and clears it
when it starts a new term or stops its campaign. `counted_match_is_durable`
shows that each positive match still names a write that covered the
leader's prefix. The proof carries that write forward even after the
reply is lost or the peer changes terms.

`AppendProbe.lean` proves that a rejected append only moves the retry
index. `appendRetryIndex_decreases` shows that it moves back when there is
room above the last match. `rejectPeer_keeps_commit` shows that hints do
not change the indexes used for quorum commit. The C++ driver uses the
Lean retry calculation and sends the next request through the usual log
checks. See Raft §5.3 for the conflict-term optimization.

[AppendFlights.lean][append-flights] models scoring replies with several
requests in flight to one follower. Each ticket names the packet it
sent. Given a reply paired with that packet, `counted_request_is_durable`
proves that it covers the exact prefix counted for the request.
`complete_keeps_durable_match` carries that fact through out-of-order
successes. Rejections keep both scores. A new generation ignores the
old tickets, including when a replica reopens in the same term. The C++
driver can opt into overlapping data appends. It keeps their send ranges
until completion and keeps speculative send positions out of quorum
counts. The proof models reply scoring and assumes the host pairs each
completion with its original request. The send scheduler is outside the
proof.

`planAppend_preserves_term_order` carries the result to the truncation and
append counts used for storage. `stepAppend_preserves_term_order` applies
it after checking the leader term. The store must still report the terms
it has on disk and apply the planned edit.

### Follow commit

`leaderCommit_has_certificate` shows that a commit advance names a local
entry from the leader's term with a quorum of matches.
`leaderCommit_covers_replicated` shows that no higher index in the input
meets those checks. `leaderCommit_mono_matches` shows that increasing the
match indexes cannot lower the result for the same configuration, term,
and log. The host still has to report durable matches and pass the local
entry terms in the range it checks.

In the cluster model, `committed_prefix_has_quorum` connects each leader
commit to an entry from the leader's term and a majority of writes of
the same command prefix. The leader counts its own disk directly. It
uses the match history for each follower in the quorum. Followers learn
the commit index through later appends. Restart forgets the known commit
index and leaves the disk log in place.

`node_commit_has_prefix` connects every positive commit index to a
recorded leader commit. When a follower accepts an append, it keeps the
old committed prefix. An index advance uses the commit advertised by the
sender and stops at the end of the batch. The proof follows the disk and
commit index used at send time. It works even if the sender has lost
its campaign or the follower has forgotten its commit index on restart.

### Follow a committed prefix through an election

`leader_completeness` proves that every higher-term leader in the fixed
voter model won with the whole committed prefix. `live_leader_completeness`
shows that the prefix is still on disk while the winning campaign stays
active. The history records the log at each win. The protocol never reads
that record.

The proof works in increasing term order. `QuorumCommit.shared_vote`
finds a voter in both majorities. Its durable write had to precede its
vote because its term cannot go backwards. The old leader can still
record the commit after the election if it counts a delayed reply.
An append from the old writer agrees with the prefix. The induction
covers appends from intervening leaders. The voter therefore has the
prefix when it compares logs for the grant that the new campaign uses.

`ComparedGrant.candidate_has_prefix` rules out a shorter candidate log
in the same tip term. If the candidate has a newer tip, its tip came
from a proposal in an intervening term. That proposal already had the
prefix by induction. Once the campaign starts with the prefix, its disk
log can only grow through the win. This is the fixed voter argument in
§5.4.3 of the Raft paper. It includes lost, reordered, and replayed
messages and crash and restart. The model has no joint membership,
snapshots, leases, or application steps in this theorem.

`commit_prefixes_comparable` compares any two leader commits. In one
term the commits follow the same series of original writes. Across
terms the later leader's log contains both prefixes. The commits can
arrive in either order. `committed_commands_agree` shows that leaders
cannot commit different commands at an index they both cover.

### Follow a command through apply and replay

The [application model][application] can apply only the next entry, and
only when the local commit index covers it. A crash or interrupted append
loses the apply cursor and the known commit index. The node waits to learn
commit again before replaying. A step records the index and full command it applies.
The record is part of the proof history and does not affect decisions.

`applied_command_was_committed` follows each apply event to the original
leader commit. `applied_commands_agree` compares two such events at one
index. They apply the same command, including on replay after restart.

`committedEntries` picks the longest recorded commit. Every other commit
is a prefix, so a late record for an earlier index cannot shorten that
sequence. `applied_prefix` shows that each replica applies an initial part
of the sequence in order. `machineState_at_applied` gives the result of
running a deterministic transition from the common initial state through
that prefix. At the same applied index the values agree.

This is the fixed voter model with interrupted appends and no snapshots.
External side effects and application storage need separate proofs.

### Order two observations

[Observation order][observation-order] follows an entry from a committed
prefix back to its original proposal. Each proposal has a term and index.
A proposal made after invocation can commit only past the commit length
at invocation. Repeated payloads can have different positions.

`observations_in_real_time` compares an observation with a later one that
waits for a new proposal. If the second invocation follows the first
observation, its applied index must be greater. The proposal can be a
no-op for a read. The host still has to append after invocation, wait for
that entry, and return the value from the observed prefix.

[Commit points][commit-point] identify the leader step that first covers
an index. `write_commit_point` finds that step for an applied proposal
made after invocation. `observation_commit_point` finds it for the applied
index a read observed. The value at that index is the same at the commit
step and at response. One step can commit both an older write and the read's
no-op. The order within that step follows the log positions.

### Follow a client reply

The [client model][client-model] allocates one request slot per invocation.
A successful submission saves its proposal. `submission_source` shows that
this is the new proposal for that command. Different slots can hold the
same payload.

`response_source` connects the reply to the applied entry by term and
index. A write returns completion for its own index. A read checks the
leader again and returns the value from the current applied index. A
concurrent write can appear in that value. An entry from a later term at
the same index cannot complete the old request.

The model covers one submission per invocation and leaves unanswered
requests in the history. [Client history][client-history] follows a reply
back to its invocation. The submitted proposal was absent at invocation.
`response_commit_point` uses that fact to place each reply at its first
commit through the returned index, within the invocation interval.
`responses_in_real_time` compares two replies on a client path. If the
first reply arrived before the second call, the first index is strictly
smaller. An overlapping read and write can share an index. The read then
sees that write. `completed_replies` checks every recorded reply against
one final commit sequence. Each write names its own command. Each read
uses the value of that sequence through its observed index. A later
crash or replay does not change either result.

`committed_owner` finds the one request slot for each committed entry.
The slot still names the proposal after a reply. An unanswered write
that commits also has a slot. `proposal_invoked` connects that slot to
its invocation and command. `reply_slots` gives each reply its answered
slot and shows that no slot produces two replies. A retry is a separate
invocation in this model.

The [sequential machine][sequential-client] runs writes and reads with no
replicas. `execute_writes` runs the writes from a committed prefix in log
order and gives the same value as apply. `sequential_read` places one read
after those writes and gives the same answer as the recorded reply.

`State.schedule` visits each committed index in order. It puts the write
at that index before the reads that observed it. `schedule_ordered_with_ties`
orders those reads by request ID. IDs follow invocation order, so this
also orders separate calls that read the same applied index. `execute_schedule` runs
all these calls together and returns the recorded read values. The schedule
includes writes that committed without a reply.

`schedule_owner` names the request for each call. `scheduled_invocation`
traces the call to its invocation. `reply_in_schedule` finds a call with
the recorded result for every reply. `schedule_nodup` and
`schedule_owner_injective` ensure each request runs at most once.

`Reached.linearizable` gives one sequential run for the whole client
history. A reply sent before a later invocation precedes that call in
this run. The real-time argument also covers an unanswered write that
committed. Uncommitted writes and unanswered reads can be omitted.

The theorem covers the fixed voter model with crashes and interrupted
appends. It models a pure state machine and one submission per request.
Relating the client steps to the native host still needs a proof.

### Follow a voter change

The host tracks acknowledgments and gives Lean the durable match indexes.
`votersCaughtUp_has_match` shows that each added voter has a match through
the chosen index. `membershipCaughtUpThrough_has_match` applies that rule
while a stable leader checks its learners. `membershipCaughtUp_has_match`
uses the leader's log tip as the index. The driver can choose an earlier
index with a catch-up margin. It never chooses an index before its current
snapshot. An existing voter can lag. The host can cancel learner catch-up
before a joint entry is written.

The leader waits for its pending log entries to commit before changing
quorums. `appendMembership_drains_log` states that rule.
`planMembership_finishes_committed_joint` shows that the final entry uses
the joint entry's new voters and that the joint entry has committed.
`appendMembership_shares_side` shows that both configurations require a
majority of one common voter list. When entering joint consensus this is
the old list. When leaving it this is the new list. The old and new stable
lists can be disjoint. `appendMembership_quorums_intersect` finds a shared
voter in two quorums across either step.
`elected_same_candidate_after_membership_append` uses the shared voter
across either step. Two winning campaigns in one term name the same
candidate when their grants agree with one vote record for that term.
`commitAsLeader_intersects_election` finds a voter that matched a commit
advance and granted a vote in a winning campaign under a configuration
that requires a majority of the same list. The match identifies the
voter's log at the time of replication. The lemma does not establish
what was in that log when it voted.

[MembershipLog.lean][membership-log] models the scan of decoded entries.
`recover_take` keeps the voters after a cut that leaves their configuration
entry on disk. `recover_without_scan` covers the cached configuration when
the edit keeps that entry and appends no configuration. After compaction,
`recover_compacted_configuration` shows that the applied snapshot and
surviving suffix yield the same voter list as the original log.

[MembershipStorage.lean][membership-storage] compares the voters through
a given log index. Replicas with the same term at that index select the
same voters there when they use the same initial list and decode the
same entries. An interrupted append preserves the voters through the
old commit index. A snapshot can replace the earlier part of that
prefix when its voters come from the log at the snapshot index. The
history still uses fixed voters for elections.
`failed_append_recovers_membership_log` follows the surviving entries
back to the receiver's old log or the sender's log at the send step.
Each source must have a membership boundary. The copy uses that boundary
up to the last surviving slot. Reopen still has to learn commit before
applying any of those entries.

[MembershipWrite.lean][membership-write] follows one leader write from
`appendMembership` to the decoded slot on disk. The slot carries the
planned voters at the assigned index. An uncertain write stops the
leader. Reopen uses the planned voters if the record survived and scans
the old log if it did not. The model assumes the host encodes the planned
voters and the store reopens with complete decoded slots.
`writeMembership_keeps_boundary` connects the surviving slots to the
source log. A surviving entry is the one pending change. A lost entry
leaves the old slots in place. Neither outcome advances the boundary.

[MembershipCampaign.lean][membership-campaign] compares two replicas
that share a log prefix and recover different lengths of a suffix with
one planned configuration entry. One may reopen before the entry and
one after it. `one_entry_cut_quorums_intersect` finds a common voter in
the two quorums, even when the old and new stable lists are disjoint.
`one_entry_cut_same_candidate` uses the durable vote for that voter to
show that both successful campaigns in a term name the same candidate.
`competing_plan_same_candidate` compares two different plans from the
same prefix. If both would start a change, each still needs the old
majority. If both would finish a change, each needs the new majority.

[MembershipDrain.lean][membership-drain] follows the configuration and
commit boundary of a leader log that starts from a committed prefix.
`LeaderLog.pending` shows why the suffix above that boundary can contain
at most one planned change. The leader drains its log before adding
another configuration. As commits advance, the proof moves the boundary
past data and configuration entries. `LeaderLog.reopen` carries this
invariant through a snapshot and a shorter surviving log. The image must
come from the committed prefix, and the cut must keep that prefix. The
boundary comes from the source log. Reopen does not set the replica's
commit index to that boundary. `LeaderLog.recovered_quorums_intersect`
finds a shared voter for two surviving cuts when the commit boundaries
select the same configuration. Under the same premise,
`LeaderLog.commit_intersects_recovered_election` finds a voter that
matched a commit advance and also granted a campaign vote. The model
takes the commit boundaries from the host. It does not establish that
arbitrary leaders have that common configuration or trace the match
and vote back to their RPCs.

[MembershipCommit.lean][membership-commit] connects the commit boundary
to the index returned by the Lean export used from C. `Native.commit_spec`
shows that the result stays within the term window passed by the host
and has the same value as the core decision. `LeaderLog.advance_native`
moves the boundary by subtracting the snapshot index from that result.
The host must pass the terms after the current boundary and the match
indexes it collected for that leader. When a match score agrees with
the storage history, `native_commit_match_is_durable` follows it to a
write on that voter's disk. `StorageMatch.shared_vote` follows the same
prefix up to the voter's grant in a later campaign. Those log and vote
histories still use fixed voters.

[MembershipOverlap.lean][membership-overlap] uses an entry that both
logs keep at or beyond their commit boundaries. `matching_logs_quorums_intersect`
uses the fixed-voter log matching theorem to show that the two logs name
one transition side through that entry. Both recovered quorums need a
majority of that side. This comparison also covers a replica that has a
configuration entry on disk and has yet to learn that it committed.
`LeaderLog.compacted_cut_quorums_intersect` carries the comparison
through snapshots at different indexes. Each snapshot must use the
voters at the end of its own covered prefix. `compacted_campaigns_same_candidate`
uses the shared vote and durable grants to identify one candidate per
term for those two cuts. Both results still require the common logical
prefix through the two commit boundaries.

[ChangingVoters.lean][changing-voters] runs a cluster where each new
ballot uses the last configuration on that replica's disk. The winner
keeps the ballot it used to win. Its commit decision uses the latest log
configuration. A leader can write another configuration once its log
has drained. `Run.started_uses_disk_voters` connects a live ballot to
its recovered voters and synced self vote. `Run.configure_matches_write`
connects a whole log record to the decoded configuration write model.
`Run.configure_keeps_boundary` carries the source log's commit boundary
across the write. If the write fails, `Run.failed_configuration_stops`
clears the ballot and leaves the network alone. The next campaign
recovers the surviving log. The model permits replay of queued votes
and appends. It does not model snapshots or clocks.

`Changing.Reached.safe_history` covers interrupted changes, replay,
crash and reopen. Snapshot installs stay in the separate recovery model.
The theorem does not establish how a changing-voter history relates to
native I/O, apply callbacks or client observations.

### Follow a leadership change

The thesis describes `TimeoutNow` in §3.10. The host chooses the successor,
brings it up to date, and asks it to campaign. The election still uses the
regular term and vote rules. Peer progress, timeouts, and delivery of that
request are host concerns.

The contact check comes from thesis §6.2. It is a way for a disconnected
leader to stop serving requests. A successful contact check grants no read
lease. The read-only quorum round and clock-based lease in thesis §6.4
have separate correctness requirements.

[Read.lean][read] shows that a fresh contact quorum excludes a prior
higher-term election if the two quorums require majorities of a shared
voter list. `read_quorum_excludes_prior_election_by_term` uses monotone
voter terms and counts the reading leader. A remote voter cannot accept
an older append after granting a higher-term vote. The leader's own term
also excludes a prior higher-term vote by that replica. The read driver
tracks which requests were queued after the read arrived, checks the
leader term and configuration, and waits for local apply through the
starting commit index.

`ReadContacts.lean` follows the send, successful append, and counted
reply in a fixed voter history. `fresh_contacts_exclude_prior_winner`
uses the recorded grants and durable terms to rule out a higher-term
winner at invocation, through crashes and interrupted appends. The host
must pair replies with their requests.

[ReadFlightScores.lean][read-flight-scores] connects the sequence fence
and per-peer contact score to those traces. The round starts with no
fresh contacts. A higher request number counts only with the send and
acceptance for that ticket. A late reply with a lower number leaves a
newer contact in place. `append_scores_confirm_read` turns the modeled
score check into a fresh quorum. This assumes that the host matches each
completion to its own send and acceptance.

[ReadQuorum.lean][read-quorum] models taking a fence and checking it on
the same serialized driver. The check compares the driver, term, and
configuration and waits for local apply through the starting commit
index. `checked_round` follows the applied barrier to a commit in the
leader's term and the contact scores to a fresh quorum.
`checked_local_read` places the state sampled on that worker in the
original caller's interval. These results use fixed voters and the
projection of worker state and replies to the cluster history.

[ReadIndex.lean][read-index] shows why the commit index at invocation is
sufficient once the leader has committed in its own term. Its current
term commit covers every lower-term commit. The live campaign still
knows its own term's commits. `FreshReadRound.read_point` places a local
read of the applied state at invocation or at the first commit that
covers its observed index. This also covers a follower that applies
more than the read asked for. `fresh_read_response` starts the interval
at the caller, before the read reaches the leader. The reply records a
positive applied index. `replica_reply_agrees` keeps that result with its
prefix as more writes commit.

[FreshClient.lean][fresh-client] records these replies alongside writes.
Reads and writes get IDs from the same counter. A read's slot keeps its
invocation and can answer through one fresh round. The reply still names
that invocation after later writes and restarts.

[FreshSchedule.lean][fresh-schedule] replays the committed writes with
those reads. The run includes unanswered writes that committed. Each
call has one owner. Reads can share an index and the run places them in
invocation order at that index.

[FreshOrder.lean][fresh-order] proves `Fresh.Reached.linearizable`. A
write invoked after another call's reply commits at a later index. A
fresh read can use the same index. If the earlier reply came from a
write, the run puts that write first. If it came from a read, the newer
invocation ID orders the reads. The proof gives one sequential run for
the fixed voter client model and its pure state machine. Serving fresh
reads from a follower still needs a link to the native request pairing,
quorum check, apply, and response steps.

[Lease.lean][lease] gives one timing obligation. `lease_delays_election`
shows that a competing election cannot win while a contact quorum still
blocks voting. Both configurations must require a majority of one shared
voter list. `lease_window_covers` compares the send time and the voter
receipt time on a common scale. It assumes the voter's wait lasts at least
as long as the leader's window on that scale.
`lease_delays_election_after_reopen` allows the wait to start again on
reopen. The full wait must start at or after the original receipt.

`voter_waits_through_leader_window` compares elapsed ticks from separate
clocks. Scale the leader window by the fastest voter rate and add the
clock error. The result must fit the voter wait scaled by the slowest
leader rate. `lease_delays_election_on_local_clocks` uses this inequality
at the voter shared by the contact quorum and the election quorum.
`lease_delays_election_with_self` also counts the reading leader when it
has not voted in a competing election.

The native driver measures lease age from successful appends sent in a
stable voter configuration. `currentContact_by_elapsed` relates this
subtraction to the deadline in the model. The driver waits after receipt
or reopen and does not read under a lease during transfer. The host must
provide the clock guarantees and authorize peer traffic. The lemmas
assume a shared voter side and do not prove the full runtime.

### Follow a snapshot install

`hearLeader_monotone` and `hearLeader_keeps_vote` cover the term and vote
when a leader offers a snapshot. `installSnapshot_advances_commit` shows
that the new snapshot is ahead of the old commit index. When the install
keeps a suffix, `installSnapshot_keeps_tip` shows that the boundary terms
match and the log tip stays put. When it discards the suffix,
`installSnapshot_replaces_tip` shows that the snapshot position becomes
the new log tip.

[SnapshotPrefix.lean][snapshot-prefix] connects the term check to command
identity. If an image contains a committed prefix, the matching term at
its last index identifies the same commands on the receiver. Replaying
the kept suffix from the image's applied value gives the value of the
original log. The proof can follow the image from capture through writes
and restarts in the fixed voter history.

The host publishes the image before it edits the log. It removes the
old log from the end if the boundary term differs or the local log has
no entries beyond the image. The second case includes a match at the
local tip. [SnapshotRecovery.lean][snapshot-recovery] shows that reopen
selects the same suffix if removal stops partway or the first index has
already advanced. Interrupted retries can leave a shorter old log. The
proof assumes durable publication and a verified image.
`Published.recover_native_install` takes the keep or discard result from
the Lean export called by C. It shows that reopen finds the same suffix
as a completed install. Image bytes and host restoration are outside
this model.

[SnapshotVoters.lean][snapshot-voters] scans the suffix selected by
reopen. A conflicting old configuration can still be on disk after a
crash. The scan uses the verified image's voters in that case. When the
image matches the log and names the voters from its prefix, compaction
keeps the same active configuration. The fallback index can move forward.
`Published.recover_matching_membership_log` gives the membership
invariant for the suffix that reopen actually returns. The image must
cover only committed slots of the source log. The source's commit
boundary moves by the length of the covered prefix.

[ChangingSnapshots.lean][changing-snapshots] takes the image prefix from
an actual commit in the changing-voter history. Reopen keeps the prefix
that the receiver already knew was committed. A matching boundary
rebuilds the receiver's log using the image and the suffix. It also
keeps the active voters, including a newer configuration above the
image. `Changing.Reached.reopen_snapshot_matches_append` expands the
image into its committed entries. A single logical append from index
zero gives the same log and commit index as reopen after publication.
`Changing.Reached.deliver_snapshot_as_append` takes that step in the
history once the caller pairs the image with a current queued request.
`Changing.Reached.install_committed_image` constructs the send and
receive steps from a leader's current committed prefix. This allows
later elections and commits to use the reopened log. The disk view at
the new base contains the recovered suffix. The recovered voters agree
with the voters in that logical log. The steps send no append on the wire.

`AppliedRun.Reached.reopen_recaptured_image` starts from a previous
committed image and the entries applied since that image. It computes
the next image's state and voters from that part of the physical log.
Both agree with full replay through the new cursor. Each publication
cut gives the same suffix and active voters on reopen.

## End-to-end proof work

[`VoteStorage.lean`][vote-storage] models a regular vote at the return
from storage. The disk must reopen with either the old term and vote or
the new pair. A failed write stops the replica and adds no reply to the
queue. `deliverVote_refines` maps a lost write to a crash without voting.
A write that survived maps to a vote and a crash, with any grant packet
dropped before it can reach a candidate. `receiveVote_projects` connects
the vote rule to the Lean function used by the native export.

[`AppendFailure.lean`][append-failure] models the term and vote write
before the log write. A call can stop with the old disk, the new term
and old log, partway through the cut, or after the cut with some complete
replacement records. Segment storage removes files from the end of the
log. If that stops before the cut, the remaining log is an old prefix
that still extends past the cut. A call that leaves the disk alone maps
to a crash. A surviving term write on a log mismatch maps to rejection
followed by a crash. A fully surviving append maps to an append followed
by dropping the acknowledgment and
crashing the receiver. This includes a heartbeat whose only write was
the term. The failed call adds no acknowledgment to the queue and
forgets its commit index.

[`AppendStorage.lean`][append-storage] relates the recovered disk to
the append plan. `failed_append_keeps_commit` preserves the entries the
replica knew were committed during the cut and replacement.
`failed_append_was_proposed` traces each surviving command to its
original index. `failed_same_term_append_keeps_proposal` protects a
prefix from replays in the term that wrote it, even after earlier
interrupted writes. The cut leaves the common entries in place even if
the follower has not learned a commit.

`StorageReached` allows repeated interrupted appends followed by restart
and ordinary cluster steps. `StorageReached.election_safety` proves that
elections in the same term still choose one candidate. The failed step
keeps the old vote or moves to a later term. It adds no grant to the queue.
`StorageReached.disk_tip` and `StorageReached.disk_terms` show that the tip
names the last surviving entry and the terms stay in order throughout the
history. The stored term is at least as high as every term in the log.
These rules let a voter compare logs by their tips.

`StorageReached.log_matching` also covers repeated interrupted appends.
The proof traces a partial cut to the old log and a partial replacement
to the full planned edit. The comparison does not send an acknowledgment.
A term and index still name one original proposal and its prefix.

`StorageContinues` follows actual steps between two points in this history.
`StorageReached.acknowledgment_follows_write` traces an older reply past
later write failures to the successful write that sent it.
`StorageReached.acknowledgment_matches_live_leader` compares that write
to the leader's log when it counts the reply. A failed append has no reply
of its own. `StorageReached.counted_match_is_durable` keeps the original
write behind each match index. `StorageReached.committed_prefix_has_quorum`
links a leader's commit to those writes. The quorum's writes can occur
at different steps and need not describe the voters' current disks.

`StorageContinues.grant_follows_comparison_after` finds the disks used
for a vote in the same history. A request uses the candidate's log when
it started the election. A vote uses the voter's log when the request
arrives, including any earlier recovery. `StorageComparedGrant.candidate_has_prefix`
uses that comparison and the prefix from earlier winning terms.
`StorageReached.winning_campaign_unique` shows that the winning vote set
is also fixed. `StorageReached.victory_prefix_of_live_campaign` traces a
live leader's log back to the instant it won. An interrupted append cannot
start a campaign or replace the recorded vote set.

`StorageReached.leader_completeness` shows that the prefix behind a
leader commit is in every later winning log. The shared voter keeps the
prefix through ordinary and interrupted appends until it grants its vote.
A cut cannot remove entries that still match the sender's log. A partial
replacement has the same property. The later candidate compares against
that surviving prefix. The result also covers a commit recorded after the
later election if its quorum writes came earlier.

`StorageReached.committed_commands_agree` compares recorded commits
across interrupted appends. `StorageReached.node_commit_has_prefix`
traces each positive commit index back to a recorded leader commit.
The failed follower forgets its commit index. It can learn the prefix
again after reopen from a request queued before the failure. The apply
model resets its cursor on the same step. When the replica learns commit
again, it can replay only the entries in the committed prefix.

[`AppendWindow.lean`][append-window] connects the native append export
with the full log view. The driver can leave out entries through the
earlier of the commit and previous indexes, starting no earlier than its
snapshot. It takes the boundary term from the same log. `append_window`
shows that adding the omitted count back to the keep count gives the
same edit. The term, vote, role, commit decision, and tip also agree.
The C++ caller still has to pass the right view and store the result
before releasing a reply.

[`DeferredAppend.lean`][deferred-append] models async follower append.
Prepare computes the write plan without changing the replica or sending
a reply. One ticket owns the pending write. The plan writes term and vote
together before replacing the suffix. Reopen keeps the ticket sequence.
A late completion cannot finish another request.

`finish_in_refines` connects a matching completion to the cluster history.
The receiver stays unchanged while the job is pending. The request still
has a copy in the modeled network. A synced job takes the normal receive
step. A failed job takes the interrupted write step. Canceling before any
writes takes the crash step with no new disk state.

The native follower uses `quorumkit_prepare_append` to compute a new Lean
state without changing its live handle. It saves term and vote before
writing the log suffix. It installs the new handle after the required
writes finish. An error stops the follower and leaves the reply unset.

`Driver::PrepareAppend` hands the host a job that owns the write plan and
request bytes. It runs the existing storage calls in order. The driver
keeps the next Lean state on its own thread and waits for the matching
completion before it can apply or reply. Other driver events and reads
wait. The host must drain old I/O before reopening the store. Ignoring
a stale completion cannot undo a write made by an old worker.

The Lean model proves the prepare and completion rules. It assumes the
host follows that I/O contract. It does not prove C++ object lifetime,
thread handoff, or the behavior of a storage implementation.

1. Connect runtime executions to model steps. Each successful append
   reply must name the prefix the store made durable. The store must
   remember each granted vote across a crash. The argument covers the
   storage calls, the C boundary, and authenticated peer identity.
2. Carry the on-disk image and its suffix through successive open,
   install, and capture operations. The logical history includes the
   entries behind each image. The runtime still needs a link from the
   published files to that history. The application must load the same
   state as replay of the committed prefix.
3. Connect client histories to native apply and replies. Include commit
   barriers and fresh-quorum reads. Keep lease timing and voter holdoff
   separate. Prove progress under timing and availability assumptions.

The cluster theorems cover reachable histories of the Lean model. A
refinement proof must account for each allowed runtime execution,
including the driver's disk writes and the application's state.

## Verification and alternative designs

This survey covers work that changes a Raft rule, clarifies a proof
obligation, or helps explain the choices in the Lean core. It groups
variants by the rule they change. Papers that use Raft unchanged as a
component, benchmark it, or tune a deployment are outside the survey.
The entries below are comparison material unless the code guide names
them as a source for a rule.

| Topic | Work | Relevance to QuorumKit |
| --- | --- | --- |
| Independent implementation | Howard et al., [*Raft Refloated: Do We Have Consensus?*][refloated] (SIGOPS OSR, 2015) | Independent implementation and simulation. The paper tries election backoff and changes to election timing under contention. These are scheduling ideas for the host. |
| Whole-system proofs | Wilcox et al., [*Verdi*][verdi] (PLDI 2015), and Woos et al., [*Planning for Change in a Formal Verification of the Raft Consensus Protocol*][planning] (CPP 2016) | The later Coq proof connects network executions to state machine safety and linearizability. Its Raft model omits dynamic reconfiguration and log compaction. The proof structure is useful when moving from local lemmas to cluster invariants. |
| Single-server changes | Ongaro, [*Bug in single-server membership changes*][erratum] (2015) | Read with thesis §4.1. A one-peer difference alone is not a proof across terms and local logs. QuorumKit uses the two-step scheme in thesis §4.3. |
| Logless reconfiguration | Schultz et al., [*Design and Analysis of a Logless Dynamic Reconfiguration Protocol*][mongo-design] (OPODIS 2021) and [*Formal Verification of a Distributed Dynamic Reconfiguration Protocol*][mongo-proof] (CPP 2022) | MongoRaftReconfig keeps configuration state apart from the operation log. Its TLA+ proof of Leader Completeness and State Machine Safety shows the invariants a reconfiguration proof must account for. |
| Reconfiguration abstraction | Honoré et al., [*Adore: Atomic Distributed Objects with Certified Reconfiguration*][adore] (PLDI 2022) | Models histories and configuration changes with election and commit markers. Joint consensus is one of the schemes addressed in the framework. A proof about a particular implementation still needs a refinement argument. |
| Lightweight voters | Paris and Long, [*Pirogue, a lighter dynamic version of the Raft distributed consensus algorithm*][pirogue] (IPCCC 2015) | Studies dynamic voting and a design with a witness. Every voter in the current core is a log replica. A learner is a log replica that has yet to gain a vote. |
| Quorum design | Howard et al., [*Flexible Paxos: Quorum Intersection Revisited*][flexible] (OPODIS 2016) | Separates quorum intersection by protocol phase in Paxos. Raft's election and commit proofs need their own intersection arguments before any similar change. QuorumKit uses Raft majorities. |
| Replication order | Cao et al., [*PolarFS*][polarfs] (VLDB 2018), and Gu et al., [*Raft with Out-of-Order Executions*][out-of-order] (2021) | ParallelRaft explores out-of-order replication and execution for storage. Gu et al. formalize variants and show why concurrent execution needs a rule for entries left behind after failover. The QuorumKit commit and apply path is an ordered prefix. |
| Replication and compaction | Zhang et al., [*LSM-Raft: Optimizing Raft for LSM-tree Store*][lsm-raft] (2025) | Allows compacted tables to represent ranges of log entries and models the altered log rules in TLA+. The Lean core checks individual log positions and one snapshot boundary. |
| Log repair | Guo et al., [*Accurate and efficient follower log repair for Raft-replicated database systems*][repair] (2021) | Studies speeding up follower repair. A leader can change how it searches for a matching prefix. The follower still needs the index and term check before writing. |
| Write latency | Park and Ousterhout, [*Exploiting Commutativity For Reducing the Cost of Replication*][curp] (NSDI 2019) | CURP can sit on top of an existing replication protocol. It adds a fast path for commuting operations and uses witnesses for recovery. The core treats commands as opaque and does not use their commutativity. |
| Read latency | Davis, Demirbaş, and Deng, [*LeaseGuard: Raft Leases Done Right*][leaseguard] (2026) and [*Towards Reconfigurable Linearizable Reads*][read-reconfig] (2024 preprint) | LeaseGuard formalizes lease-based reads across Raft elections. The latter work changes read strategies with token quorums. Both require a read protocol with its own assumptions. |
| Fault model | Wang et al., [*ENGRAFT: Enclave-guarded Raft on Byzantine Faulty Nodes*][engraft] (CCS 2022) | Uses trusted execution to change the fault model. The core assumes crash faults. Authentication of a peer does not make its messages Byzantine-safe. |

[raft]: https://raft.github.io/raft.pdf
[thesis]: https://web.stanford.edu/~ouster/cgi-bin/papers/OngaroPhD.pdf
[tla]: https://github.com/ongardie/raft.tla
[refloated]: https://doi.org/10.1145/2723872.2723876
[verdi]: https://homes.cs.washington.edu/~mernst/pubs/verify-distsystem-pldi2015.pdf
[planning]: https://homes.cs.washington.edu/~mernst/pubs/raft-proof-cpp2016.pdf
[erratum]: https://groups.google.com/g/raft-dev/c/t4xj6dJTP6E/m/d2D9LrWRza8J
[mongo-design]: https://doi.org/10.4230/LIPIcs.OPODIS.2021.26
[mongo-proof]: https://arxiv.org/abs/2109.11987
[adore]: https://www.cs.yale.edu/flint/publications/adore.pdf
[pirogue]: https://escholarship.org/uc/item/6r48947x
[flexible]: https://doi.org/10.4230/LIPIcs.OPODIS.2016.25
[polarfs]: https://www.vldb.org/pvldb/vol11/p1849-cao.pdf
[out-of-order]: https://doi.org/10.21655/ijsi.1673-7288.00257
[lsm-raft]: https://doi.org/10.1145/3769805
[repair]: https://doi.org/10.1007/s11704-019-8349-0
[curp]: https://www.usenix.org/conference/nsdi19/presentation/park
[leaseguard]: https://arxiv.org/abs/2512.15659
[read-reconfig]: https://arxiv.org/abs/2404.05470
[engraft]: https://doi.org/10.1145/3548606.3560639
[vote]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Vote.lean
[election]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Election.lean
[cluster-history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory.lean
[vote-storage]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/VoteStorage.lean
[append-failure]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Model/AppendFailure.lean
[append-storage]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/AppendStorage.lean
[deferred-append]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/DeferredAppend.lean
[append-window]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/AppendWindow.lean
[cluster-model]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Model.lean
[election-safety]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/ElectionSafety.lean
[log-matching]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/LogMatching.lean
[durable-matches]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/DurableMatches.lean
[cluster-commit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Commit.lean
[leader-completeness]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/LeaderCompleteness.lean
[application]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Application.lean
[observation-order]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/ObservationOrder.lean
[commit-point]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/CommitPoint.lean
[append-flights]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/AppendFlights.lean
[read-flight-scores]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ReadFlightScores.lean
[read-quorum]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ReadQuorum.lean
[client-model]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Client.lean
[client-history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/ClientHistory.lean
[sequential-client]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/SequentialClient.lean
[state-machine-safety]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/StateMachineSafety.lean
[step-facts]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Model/StepFacts.lean
[log-transitions]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Model/LogTransitions.lean
[vote-history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Model/VoteHistory.lean
[grants]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Model/Grants.lean
[replica-ballot]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ReplicaBallot.lean
[vote-flights]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/VoteFlights.lean
[campaign-write]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/CampaignWrite.lean
[write-leadership]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Log/Leadership.lean
[write-indexes]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Log/WriteIndexes.lean
[merge-prefix]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Log/MergePrefix.lean
[provenance]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Log/Provenance.lean
[append-source]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Replication/AppendSource.lean
[acknowledgment]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Replication/Acknowledgment.lean
[append]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Append.lean
[log]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Log.lean
[follower]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Follower.lean
[edit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Edit.lean
[window]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Window.lean
[commit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Commit.lean
[quorum]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Quorum.lean
[read]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Read.lean
[read-index]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/ReadIndex.lean
[fresh-client]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/FreshClient.lean
[fresh-schedule]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/FreshSchedule.lean
[fresh-order]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/FreshOrder.lean
[lease]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Lease.lean
[membership]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Membership.lean
[membership-log]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/MembershipLog.lean
[membership-storage]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/MembershipStorage.lean
[membership-campaign]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/MembershipCampaign.lean
[membership-commit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/MembershipCommit.lean
[membership-drain]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/MembershipDrain.lean
[membership-overlap]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/MembershipOverlap.lean
[membership-write]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/MembershipWrite.lean
[changing-apply]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingApplication.lean
[changing-snapshots]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingSnapshots.lean
[changing-voters]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingVoters.lean
[replica]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Replica.lean
[snapshot]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Snapshot.lean
[snapshot-prefix]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/SnapshotPrefix.lean
[snapshot-recovery]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/SnapshotRecovery.lean
[snapshot-voters]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/SnapshotVoters.lean
