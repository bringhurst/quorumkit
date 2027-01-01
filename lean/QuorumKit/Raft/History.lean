import QuorumKit.Raft.History.Application.ChangingApplication
import QuorumKit.Raft.History.Application.StateMachineSafety
import QuorumKit.Raft.History.Client.ChangingClients
import QuorumKit.Raft.History.Client.ClientHistory
import QuorumKit.Raft.History.Client.ClientLinearizability
import QuorumKit.Raft.History.Client.ClientOwnership
import QuorumKit.Raft.History.Client.FreshClient
import QuorumKit.Raft.History.Client.FreshOrder
import QuorumKit.Raft.History.Client.FreshSchedule
import QuorumKit.Raft.History.Client.Model
import QuorumKit.Raft.History.Client.SequentialClient
import QuorumKit.Raft.History.Commit.CommitPoint
import QuorumKit.Raft.History.Commit.Quorum
import QuorumKit.Raft.History.Commit.Window
import QuorumKit.Raft.History.Election.CampaignWrite
import QuorumKit.Raft.History.Election.ElectionSafety
import QuorumKit.Raft.History.Election.ReplicaBallot
import QuorumKit.Raft.History.Election.VoteFlights
import QuorumKit.Raft.History.Log.LogMatching
import QuorumKit.Raft.History.Membership.Admission
import QuorumKit.Raft.History.Membership.ChangingVoters
import QuorumKit.Raft.History.Membership.Learner
import QuorumKit.Raft.History.Membership.MembershipCampaign
import QuorumKit.Raft.History.Membership.MembershipCommit
import QuorumKit.Raft.History.Membership.MembershipOverlap
import QuorumKit.Raft.History.Membership.MembershipStorage
import QuorumKit.Raft.History.Membership.MembershipWrite
import QuorumKit.Raft.History.Membership.QuorumMargin
import QuorumKit.Raft.History.Persistence.AppendStorage
import QuorumKit.Raft.History.Persistence.VoteStorage
import QuorumKit.Raft.History.Read.ChangingObservations
import QuorumKit.Raft.History.Read.ChangingReadQuorum
import QuorumKit.Raft.History.Read.ChangingReads
import QuorumKit.Raft.History.Read.FreshReadReply
import QuorumKit.Raft.History.Read.MembershipRead
import QuorumKit.Raft.History.Read.ObservationOrder
import QuorumKit.Raft.History.Read.ReadContacts
import QuorumKit.Raft.History.Read.ReadIndex
import QuorumKit.Raft.History.Read.ReadQuorum
import QuorumKit.Raft.History.Replication.AppendFlights
import QuorumKit.Raft.History.Replication.AppendWindow
import QuorumKit.Raft.History.Replication.DeferredAppend
import QuorumKit.Raft.History.Replication.DurableMatches
import QuorumKit.Raft.History.Replication.PrefixPreservation
import QuorumKit.Raft.History.Snapshot.Capture
import QuorumKit.Raft.History.Snapshot.CaptureNative
import QuorumKit.Raft.History.Snapshot.ChangingSnapshots
import QuorumKit.Raft.History.Snapshot.Demand
import QuorumKit.Raft.History.Snapshot.Grace
import QuorumKit.Raft.History.Snapshot.SnapshotPrefix
import QuorumKit.Raft.History.Snapshot.SnapshotRecovery
import QuorumKit.Raft.History.Snapshot.SnapshotVoters

/-!
# Can two leaders commit different entries at index 7?

Have a majority write A's entry for Steve in A's term. Hold back the
replies and let C start an election. Can C put Shirley at index 7
before A hears back? Work through Figure 8 and §5.4 of the
[Raft paper](https://raft.github.io/raft.pdf).

Start with a fixed voter list in `History/Model.lean`. The proof keeps
a record of every grant and write. Only the proof sees that record.

* `Election/ElectionSafety.lean` rules out two winners in one term.
* `Log/LogMatching.lean` follows a shared entry back to its first write.
* `Replication/DurableMatches.lean` finds the writes behind A's replies.
* `Commit/Quorum.lean` puts those writes together at a current-term entry.
* `Commit/LeaderCompleteness.lean` follows that prefix into C's log.
* `Commit/CommitAgreement.lean` compares the two entries in either delivery order.

Now let a voter leave. Open `Membership/ChangingVoters.lean` for the
steps that change the voter list and the proofs that use both lists.
-/
