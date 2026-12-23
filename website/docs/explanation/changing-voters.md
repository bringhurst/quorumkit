# Safety across voter changes

Suppose a new leader lacks a committed entry. Take the first such
winner. The proof finds a voter that both wrote the committed prefix
and voted for that winner. How can it find one when each replica takes
its voters from its own log?

Start with the [election rules](./raft-proof-guide.md#follow-an-election-across-a-cluster).
The files below share the `QuorumKit.ClusterHistory.Changing` namespace.
Import `QuorumKit.ClusterHistory.Runtime.ChangingVoters` to use them together.

| File | Question |
| --- | --- |
| [Model.lean][model] | Which voters count when a replica campaigns or commits? |
| [Votes.lean][votes] | Which logs did a voter compare before granting a vote? |
| [Replication.lean][replication] | Which follower write did a reply acknowledge? |
| [Writes.lean][writes] | Which leader first wrote an entry? |
| [Commit.lean][commit] | Who wrote the prefix that a leader committed? |
| [Safety.lean][safety] | Why does every later winner have that prefix? |

## Trace a vote to the logs it compared

`Run.started_request_source` shows that a new request carries the log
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

## Trace a log entry to its writer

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

## Trace a match index to a follower write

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
its log since acceptance. The proof of `Changing.Reached.safe_history` below
establishes that premise across voter changes.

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

## Find a majority for a committed prefix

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

## Find the shared voter across configurations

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

## Prove election safety and leader completeness together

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

## Follow apply and snapshot recovery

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

## Order client writes and reads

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

[model]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingVoters/Model.lean
[votes]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingVoters/Votes.lean
[replication]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingVoters/Replication.lean
[writes]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingVoters/Writes.lean
[commit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingVoters/Commit.lean
[safety]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingVoters/Safety.lean
[changing-apply]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingApplication.lean
