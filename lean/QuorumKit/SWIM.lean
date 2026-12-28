import QuorumKit.SWIM.Gossip
import QuorumKit.SWIM.Probe
import QuorumKit.SWIM.Reports

/-!
# SWIM

Run a probe with `Peer.probe`, `Peer.receive` and `Peer.timeout`.
Each step returns packets and the observer's next timer through
`Step.next`. Pass the result to `View.observe` with the incarnation
at probe start. `Owner.refute` answers a suspicion about this node.
Use `Gossip.record` for each new report and `Gossip.attach` on each send.
-/
