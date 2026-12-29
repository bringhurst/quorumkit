import QuorumKit.HistoryChecks.ReplicatedLog

/-!
# Can we compare two committed histories from offset zero?

The adapter has one log ID, a starting offset and a trusted prefix for
each reading. Check the two lengths before copying any bytes. A prefix
must end exactly where its suffix begins. The caller authenticates both.
-/

namespace QuorumKit.HistoryChecks.Native

/-- Zero permits comparison. One and two name the first input that needs
its prefix. Three rejects readings of different logs. -/
@[export quorumkit_lean_log_coverage]
def coverage (leftLog leftBase leftCount rightLog rightBase rightCount : UInt64) : UInt8 :=
  if leftLog != rightLog then 3
  else if leftBase != leftCount then 1
  else if rightBase != rightCount then 2
  else 0

/-- The adapter puts the trusted prefix first in each array. Keep each
record as a separate byte array so empty records also have positions. -/
@[export quorumkit_lean_log_difference]
def difference (left right : Array ByteArray) : Option Nat :=
  ReplicatedLog.difference 0 left.toList right.toList

end QuorumKit.HistoryChecks.Native
