import QuorumKit.Paxos.History.Acceptor
import QuorumKit.Paxos.History.Selection
import QuorumKit.Paxos.History.Agreement
import QuorumKit.Paxos.History.Log
import QuorumKit.Paxos.History.Native

/-!
# What survives a change of cashier?

Follow one disk through `Recorded.report`, then follow a vote through
`Execution.preserves`. `Execution.agreement` settles a single drawing.
`Execution.prefix_agreement` applies it across the shop's log.
`select_command` explains how the host finds the command to propose.
-/
