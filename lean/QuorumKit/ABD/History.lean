import QuorumKit.ABD.History.Copies
import QuorumKit.ABD.History.Linearizability
import QuorumKit.ABD.History.Native
import QuorumKit.ABD.History.Records
import QuorumKit.ABD.History.Replica

/-!
# From a sign on disk to a later read

`History.read_after` finds the server that connects two operations.
`History.Trace.linearizable` uses that server and the writer's counter
to construct a sequential account of every completed call.
-/
