import QuorumKit.ABD
import QuorumKit.ABD.Native
import QuorumKit.Paxos
import QuorumKit.Paxos.Native
import QuorumKit.Paxos.Native.Fast
import QuorumKit.Paxos.Native.Ring
import QuorumKit.Raft
import QuorumKit.Raft.Native

/-!
# QuorumKit

What must survive a crash before a peer can reply? Follow a name in
`QuorumKit.ABD.Server`, a promise in `QuorumKit.Paxos.Acceptor` or a
vote in `QuorumKit.Raft.Vote`. The native library includes the local rules.
Import each protocol's `History` module to follow a decision across machines.
-/
