import QuorumKit.ABD.Copies
import QuorumKit.ABD.Replica

/-!
# An atomic register

Can Bob announce a name that only one server has seen? Run
`lean/examples/abd/Sign.lean` and follow the write-back in `ABD.Client`.
Import `QuorumKit.ABD.History` to check what reaches the next reader.
-/
