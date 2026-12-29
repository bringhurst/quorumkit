import QuorumKit.BPCon.Native.Records

/-!
# When can A sign?

A receives three approvals for Steve. Stop just before signing the
vote. What will A remember after a crash? Give the store the complete
new image first. Release the text for signing only after that save.

Follow the three honest voter actions in Lamport, *Byzantizing Paxos
by Refinement*, §§5 and 6.1. The host checks the proposal and each
signature. The rules below check what the signed statements mean.
-/

namespace QuorumKit.BPCon.Native

/-- A store writes `image.bytes`. The matching key signs `text`. -/
structure Save where
  image : Image
  text : ByteArray
  deriving DecidableEq

/-- A forwarded 1b carries its own signature. The host authenticates
`payload` followed by `peer` under that voter's key. -/
structure Page where
  peer : UInt8
  payload : ByteArray

namespace Image

/-- Refuse a seventeenth name. Each earlier approval must still fit. -/
def stage (i : Image) (disk : Disk ByteArray) (body : List UInt8) : Option Save := do
  let next := { i with disk }
  guard next.valid
  return ⟨next, ⟨(body ++ [i.peer]).toArray⟩⟩

/-- Promise a higher ballot. Freeze the report at the same save. -/
def prepare (i : Image) (round : UInt64) : Option Save := do
  let (disk, row) ← i.disk.prepare i.peer.toNat round.toNat
  let answer : Answer := ⟨i.drawing, row⟩
  guard answer.valid
  i.stage disk answer.body

/-- Check one 1c. Zero asks for BP3a. A positive prior ballot asks
for BP3c with condition (b′). A bad page rejects the whole request. -/
def approve (i : Image) (round : UInt64) (name : ByteArray) (prior : UInt64)
    (pages : List Page) : Option Save := do
  let approval : Subject := ⟨i.drawing, .approval, round, name⟩
  guard (approval.valid && decide (pages.length ≤ i.drawing.size))
  let reports ← pages.mapM fun p => Answer.read i.drawing p.peer p.payload
  let proof : Justification ByteArray := ⟨reports, if prior = 0 then none else some prior.toNat⟩
  let disk ← i.disk.approve i.drawing.roster ⟨approval.choice, proof⟩
  i.stage disk approval.body

/-- Check a quorum of matching approvals. Change the kind under the
signature to 2b only after the voter accepts this instruction. -/
def cast (i : Image) (round : UInt64) (name payload signers : ByteArray) : Option Save := do
  let approval : Subject := ⟨i.drawing, .approval, round, name⟩
  guard (approval.check payload signers)
  let disk ← i.disk.cast i.drawing.roster approval.choice (approval.statements signers)
  i.stage disk { approval with stage := .vote }.body

end Image
end QuorumKit.BPCon.Native
