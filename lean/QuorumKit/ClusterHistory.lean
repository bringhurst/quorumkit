import QuorumKit.ClusterHistory.ElectionSafety
import QuorumKit.ClusterHistory.LogMatching
import QuorumKit.ClusterHistory.DurableMatches
import QuorumKit.ClusterHistory.Commit
import QuorumKit.ClusterHistory.StateMachineSafety
import QuorumKit.ClusterHistory.Runtime.SnapshotPrefix
import QuorumKit.ClusterHistory.Replication.PrefixPreservation
import QuorumKit.ClusterHistory.Runtime.VoteStorage
import QuorumKit.ClusterHistory.Runtime.ReplicaBallot
import QuorumKit.ClusterHistory.Runtime.VoteFlights
import QuorumKit.ClusterHistory.Runtime.CampaignWrite
import QuorumKit.ClusterHistory.Runtime.AppendStorage
import QuorumKit.ClusterHistory.Runtime.AppendFlights
import QuorumKit.ClusterHistory.Runtime.AppendWindow
import QuorumKit.ClusterHistory.Runtime.DeferredAppend
import QuorumKit.ClusterHistory.Runtime.SnapshotRecovery
import QuorumKit.ClusterHistory.Runtime.SnapshotVoters
import QuorumKit.ClusterHistory.ObservationOrder
import QuorumKit.ClusterHistory.ReadContacts
import QuorumKit.ClusterHistory.Runtime.ReadQuorum
import QuorumKit.ClusterHistory.Runtime.MembershipStorage
import QuorumKit.ClusterHistory.Runtime.MembershipWrite
import QuorumKit.ClusterHistory.Runtime.MembershipCampaign
import QuorumKit.ClusterHistory.Runtime.MembershipCommit
import QuorumKit.ClusterHistory.Runtime.MembershipOverlap
import QuorumKit.ClusterHistory.Runtime.ChangingApplication
import QuorumKit.ClusterHistory.Runtime.ChangingClients
import QuorumKit.ClusterHistory.Runtime.ChangingObservations
import QuorumKit.ClusterHistory.Runtime.ChangingReadQuorum
import QuorumKit.ClusterHistory.Runtime.ChangingReads
import QuorumKit.ClusterHistory.Runtime.ChangingSnapshots
import QuorumKit.ClusterHistory.Runtime.ChangingVoters
import QuorumKit.ClusterHistory.CommitPoint
import QuorumKit.ClusterHistory.ReadIndex
import QuorumKit.ClusterHistory.Client
import QuorumKit.ClusterHistory.ClientHistory
import QuorumKit.ClusterHistory.ClientOwnership
import QuorumKit.ClusterHistory.SequentialClient
import QuorumKit.ClusterHistory.ClientLinearizability
import QuorumKit.ClusterHistory.FreshReadReply
import QuorumKit.ClusterHistory.FreshClient
import QuorumKit.ClusterHistory.FreshSchedule
import QuorumKit.ClusterHistory.FreshOrder

/-!
# Cluster history proofs

Start with `ClusterHistory/Model.lean` for the executable steps. Read
`ElectionSafety.lean` for one winner per term, `LogMatching.lean` for
agreement through a shared entry, and `DurableMatches.lean` for the
follower writes a leader has counted. `Commit.lean` puts those writes
together into a quorum. These files sit next to the model.

`Model/` explains what each step did. `Log/` follows original command
writes and log repair. `Replication/` follows requests and replies
through the network. The native library imports none of these modules.
-/
