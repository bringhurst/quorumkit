import QuorumKit.BPCon.Native.Save

/-!
# Which names can Alice take home?

Three approvals let a voter cast one vote. Alice still needs three
votes. Ask for the exact bytes the host authenticated. See Lamport,
*Byzantizing Paxos by Refinement*, §§5 and 6.1.
-/

namespace QuorumKit.BPCon.Native

/-- A learner needs 2b votes. The host checks the signatures on
`payload` followed by each corresponding byte of `signers`. -/
@[export quorumkit_lean_bpcon_decision]
def decision (group : ByteArray) (configuration : UInt64) (keys : ByteArray) (slot round : UInt64)
    (command payload signers : ByteArray) : Bool :=
  let drawing : Drawing := ⟨group, configuration, keys, slot⟩
  (Subject.mk drawing .vote round command).check payload signers

@[export quorumkit_lean_bpcon_drawing]
def drawing (group : ByteArray) (configuration : UInt64) (keys : ByteArray) (slot : UInt64) : Drawing :=
  ⟨group, configuration, keys, slot⟩

@[export quorumkit_lean_bpcon_create]
def create (d : Drawing) (peer : UInt8) : ByteArray :=
  let image : Image := ⟨d, peer, {}⟩
  if image.valid then image.bytes else ByteArray.empty

@[export quorumkit_lean_bpcon_open]
def voter (d : Drawing) (peer : UInt8) (data : ByteArray) : Option Image := do
  return ⟨d, peer, ← Image.read d peer data⟩

/-- Show the operator which ballots reached disk. Keep names private. -/
@[export quorumkit_lean_bpcon_status]
def status (i : Image) : Array UInt64 :=
  let last (v : Option (Choice ByteArray)) := (v.map Choice.ballot).getD 0
  #[UInt64.ofNat i.disk.floor, UInt64.ofNat (last i.disk.approvals.head?),
    UInt64.ofNat (last i.disk.vote), UInt64.ofNat i.disk.approvals.length]

/-- Keep the two byte strings together across the C boundary. An empty
array means the voter refused the step. -/
private def stage : Option Save → Array ByteArray
  | none => #[]
  | some save => #[save.image.bytes, save.text]

@[export quorumkit_lean_bpcon_prepare]
def prepare (i : Image) (round : UInt64) : Array ByteArray :=
  stage (i.prepare round)

@[export quorumkit_lean_bpcon_page]
def page (peer : UInt8) (payload : ByteArray) : Page := ⟨peer, payload⟩

@[export quorumkit_lean_bpcon_approve]
def approve (i : Image) (round : UInt64) (name : ByteArray) (prior : UInt64)
    (pages : Array Page) : Array ByteArray :=
  stage (i.approve round name prior pages.toList)

/-- Rebuild the common text. The host checks the signature of each
approver on this body followed by that voter's number. -/
@[export quorumkit_lean_bpcon_body]
def approvalBody (i : Image) (round : UInt64) (name : ByteArray) : ByteArray :=
  ⟨(Subject.mk i.drawing .approval round name).body.toArray⟩

@[export quorumkit_lean_bpcon_cast]
def cast (i : Image) (round : UInt64) (name payload signers : ByteArray) : Array ByteArray :=
  stage (i.cast round name payload signers)

end QuorumKit.BPCon.Native
