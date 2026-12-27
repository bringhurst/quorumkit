import QuorumKit.Paxos.History.Acceptor
import QuorumKit.Paxos.History.Ballot
import QuorumKit.Paxos.History.Selection
import QuorumKit.Paxos.History.Agreement
import QuorumKit.Paxos.History.Families
import QuorumKit.Paxos.History.Log
import QuorumKit.Paxos.History.Mask
import QuorumKit.Paxos.History.Native
import QuorumKit.Paxos.History.Delivery
import QuorumKit.Paxos.History.Accepted
import QuorumKit.Paxos.History.Consensus
import QuorumKit.Paxos.History.Prepare
import QuorumKit.Paxos.History.Checkpoint
import QuorumKit.Paxos.History.Recovery
import QuorumKit.Paxos.History.Journal
import QuorumKit.Paxos.History.FamilyRecovery
import QuorumKit.Paxos.History.Read

/-!
# What survives a change of cashier?

Follow one disk through `Recorded.report`, then follow a vote through
`Execution.preserves`. `Execution.agreement` settles a single drawing.
`Execution.prefix_agreement` applies it across the shop's log.
`Family.Run.agreement` uses the same induction with named sets.
`select_command` explains how the host finds the command to propose.
`next_ballot` checks that a fresh ballot belongs to the caller.
`freeze_prepare` counts the distinct voters in the table the host closes.
`learned_mask` and `family_learned_mask` check the host's vote count.
`Delivery.hear_mask` and `Family.Run.chosen_mask` recover the command from the owner's vote.
`Reached.execution` builds the agreement premises from disk events.
`Delivery.prefix_agreement` checks the order a learner can show to its customers.
`Tagged.read_after` places every earlier receipt before a fresh read marker.
`Published.resume` replays the chosen suffix between two checkpoints.
`offers.intersect` locates a vote or the checkpoint covering its slot.
`offers.checkpoint_source` checks which copy the host asks for.
`Compaction.Run.refines` constructs a full history for a compact run.
`Compaction.Run.replay` recovers the same disk from each peer's journal.
`Family.Mirrors` checks compact saves against a full log with named voting sets.
-/
