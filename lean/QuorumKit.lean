import QuorumKit.Window
import QuorumKit.Native
import QuorumKit.Commit
import QuorumKit.Election
import QuorumKit.Membership
import QuorumKit.Lease
import QuorumKit.Read

/-!
# QuorumKit

Read the [Raft paper](https://raft.github.io/raft.pdf) alongside these
modules. They cite its figures and sections and refer to Ongaro's thesis
for extensions such as pre-vote. The
[proof guide](https://quorumkit.org/docs/explanation/raft-proof-guide/)
maps the papers to the transitions and names the assumptions.
-/
