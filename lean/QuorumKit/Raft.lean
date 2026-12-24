import QuorumKit.Raft.Replica
import QuorumKit.Raft.AppendProbe
import QuorumKit.Raft.Window
import QuorumKit.Raft.Snapshot
import QuorumKit.Raft.Lease
import QuorumKit.Raft.Read

/-!
# Follow a vote

B receives a request from A in term 8. Start at `Raft/Vote.lean` with
Figure 2 of the [Raft paper](https://raft.github.io/raft.pdf) open.
Would B vote for A? Change the last term in A's log and ask again.

Follow the answer through `Raft/Replica.lean`. B has to write its term
and vote before A hears the answer. To see what happens if B crashes
right there, open `Raft/History/Model.lean` and follow the grant.
-/
