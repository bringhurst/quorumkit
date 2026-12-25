import QuorumKit.Paxos.Acceptor
import QuorumKit.Paxos.Checkpoint
import QuorumKit.Paxos.Entry
import QuorumKit.Paxos.Families
import QuorumKit.Paxos.Journal
import QuorumKit.Paxos.Learner
import QuorumKit.Paxos.Proposer
import QuorumKit.Paxos.Recovery

/-!
# Who won the drawing?

Start with `Acceptor.prepare`. Each promise reports the last vote in
the slot. Collect promises with `propose`, save votes with `Acceptor.accept`
and count matching replies with `learned`.
-/
