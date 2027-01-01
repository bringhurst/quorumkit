import QuorumKit.Raft.Capture

/-!
# Can B finish copying the suffix before A takes another snapshot?

B is installing entry 20. A would normally cut again at 24. If A waits
briefly, B can ask for 21 through 24 after installation. The host starts
one clock on the first deferral above this base. Another offer cannot
restart it. Count the entire visible log above 20, including unapplied
entries. See Raft §7 for the snapshot boundary.

This rule can delay a routine local save. It never delays a vote, an
incoming installation or the cleanup of an already published prefix.
-/

namespace QuorumKit.Raft.Capture

structure Grace where
  delayMs : Nat
  logBytes : Nat
  deriving DecidableEq, Repr

structure Replay where
  active : Bool
  first : Nat
  now : Nat
  bytes : Option Nat
  ageDeadline : Option Nat
  deriving DecidableEq, Repr

/-- Independent limits on time and log growth. A missing measurement
cannot justify keeping the suffix. An earlier age alarm wins. -/
def Grace.hold (limits : Grace) (r : Replay) (why : Trigger) : Option Nat := do
  guard (why = .entries ∨ why = .bytes)
  guard (r.active ∧ r.first ≤ r.now)
  let size ← r.bytes
  guard (size < limits.logBytes)
  let stop := r.first + limits.delayMs
  let wake := min stop (r.ageDeadline.getD stop)
  guard (r.now < wake ∧ wake ≤ lastTick)
  return wake

end QuorumKit.Raft.Capture
