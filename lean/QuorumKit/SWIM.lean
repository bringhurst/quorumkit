import QuorumKit.SWIM.Probe

/-!
# SWIM

Run a probe with `Peer.probe`, `Peer.receive` and `Peer.timeout`.
Each step returns packets and the observer's next timer through
`Step.next`. A result describes one local attempt to reach a node.
-/
