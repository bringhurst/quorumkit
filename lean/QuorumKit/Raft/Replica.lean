import QuorumKit.Raft.Replica.State
import QuorumKit.Raft.Replica.Campaign
import QuorumKit.Raft.Replica.Messages
import QuorumKit.Raft.Replica.Replication
import QuorumKit.Raft.Replica.Membership
import QuorumKit.Raft.Replica.Leadership

/-!
# From a vote to a correction

Open Figure 2 of the [Raft paper](https://raft.github.io/raft.pdf).
Follow one correction through the files in `Replica/`:

1. `State.lean`: what does A remember across messages?
2. `Campaign.lean`: A asks B and C for votes.
3. `Messages.lean`: B decides how to answer A.
4. `Replication.lean`: A wins and puts Alice's correction at index 7.
5. `Membership.lean`: which voters count if D wants to join?
6. `Leadership.lean`: when can A tell Alice the correction committed?

The host writes the term, vote and entries to disk. The model in
`History/Model.lean` lets us crash B between a write and its reply.
-/
