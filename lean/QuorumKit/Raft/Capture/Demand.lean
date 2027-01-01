import QuorumKit.Raft.Capture

/-!
# Can Bob join Alice's snapshot job?

Alice froze entry 20. Bob needs at least 19. He can wait for the same
job. Carol asks for 21 after another fee arrives. The owner remembers
21 even if Alice's encoder fails. Only a published base can satisfy a
request. Joining a job gives Bob no receipt.

Use one open voter after application drains. The host checks each job's
identity and deadline. A new open starts with no jobs or requests.
-/

namespace QuorumKit.Raft.Capture

/-- Inclusive cuts on one voter. Zero means no published image, no active
job or no outstanding demand in the corresponding field. The owner keeps
the greatest requested cut until publication covers it, even while a job
is running. -/
structure Demand where
  base : Nat
  applied : Nat
  running : Nat
  wanted : Nat
  deriving Repr, DecidableEq

inductive Place where
  | invalid
  | behind
  | covered
  | join
  | defer
  | ready
  deriving Repr, DecidableEq

structure Order where
  place : Place
  wanted : Nat
  deriving Repr, DecidableEq

namespace Demand

def valid (d : Demand) : Bool :=
  d.base ≤ d.applied && d.running ≤ d.applied && d.wanted ≤ d.applied && d.applied ≤ lastCut

/-- Zero requests a new cut at the current applied position. Freeze this
number once so the caller can check the same request after a later fee. -/
def target (d : Demand) (minimum : Nat) : Nat :=
  if minimum = 0 then d.applied else minimum

/-- Drop covered demand only after observing a successful publication
and its log edit. On failure the old base leaves the request pending. -/
def pending (d : Demand) : Nat := if d.wanted ≤ d.base then 0 else d.wanted

/-- Submit a due plan or an operator's minimum. The host owns one writer.
A newer applied prefix invalidates a synchronous encoder's older view.
Leave its slot occupied until the worker releases its buffers. -/
def request (d : Demand) (minimum : Nat) : Order :=
  if !d.valid || lastCut < minimum then ⟨.invalid, d.wanted⟩
  else if d.applied < minimum then ⟨.behind, d.pending⟩
  else if d.target minimum ≤ d.base then ⟨.covered, d.pending⟩
  else
    let wanted := max d.wanted (d.target minimum)
    if d.running = 0 then ⟨.ready, wanted⟩
    else if d.running = d.applied then ⟨.join, wanted⟩
    else ⟨.defer, wanted⟩

end Demand
end QuorumKit.Raft.Capture
