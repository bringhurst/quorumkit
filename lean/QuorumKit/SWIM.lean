import QuorumKit.SWIM.Detector
import QuorumKit.SWIM.Gossip
import QuorumKit.SWIM.Probe
import QuorumKit.SWIM.Reports
import QuorumKit.SWIM.Wire

/-!
# SWIM

Start a detector with `Detector.start`. Pass one event at a time to
`Detector.step`. The host runs the timers and delivers the packets.
Use `Wire.encode` for each send and `Detector.receive` for incoming
bytes from an authenticated sender.

For a single probe use `Peer.probe`, `Peer.receive` and `Peer.timeout`.
Each step returns packets and the observer's next timer through
`Step.next`. Pass the result to `View.observe` with the incarnation
at probe start. `Owner.refute` answers a suspicion about this node.
Use `Gossip.record` for each new report and `Gossip.attach` on each send.
-/
