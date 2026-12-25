import QuorumKit.BPCon.Acceptor

/-!
# What did A sign?

A approved Steve and later voted for Shirley. A cashier hands us three
signatures over the same bytes. Could those bytes mean a vote for Steve?
Rebuild the signed text from the drawing we trust and the proposed answer.

Use transferable signatures as in Lamport, *Byzantizing Paxos by
Refinement*, §6.1. The host authenticates the bytes under each voter's
key. It checks the key list at enrollment. This rule checks their meaning.
-/

namespace QuorumKit.BPCon.Native

/-- The caller knows the drawing before it sees the receipt. Number
voters from zero in the order of their 32-byte public keys. -/
structure Drawing where
  group : ByteArray
  configuration : UInt64
  keys : ByteArray
  slot : UInt64
  deriving DecidableEq

def Drawing.size (d : Drawing) : Nat := d.keys.size / 32

def Drawing.roster (d : Drawing) : Roster := ⟨List.range d.size, d.size / 3⟩

/-- A single signature covers the common body followed by one voter number.
The command fills the rest of the body. It can contain any bytes. -/
structure Subject where
  drawing : Drawing
  stage : Stage
  round : UInt64
  command : ByteArray
  deriving DecidableEq

namespace Subject

def valid (s : Subject) : Bool :=
  let d := s.drawing
  decide (0 < d.group.size ∧ d.group.size ≤ 255 ∧ d.keys.size = 32 * d.size ∧ d.size ≤ 64 ∧
    0 < d.configuration ∧ 0 < d.slot ∧ 0 < s.round ∧ s.command.size ≤ 1024) && d.roster.valid

/-- Most significant byte first. -/
def bytes : Nat → Nat → List UInt8
  | 0, _ => []
  | n + 1, x => bytes n (x / 256) ++ [UInt8.ofNat x]

def kind : Stage → UInt8
  | .approval => 1
  | .vote => 2

def body (s : Subject) : List UInt8 :=
  let d := s.drawing
  "QuorumKit/BPCon/1/voter/".toUTF8.data.toList ++ [kind s.stage, UInt8.ofNat d.group.size] ++
    d.group.data.toList ++ bytes 8 d.configuration.toNat ++ [UInt8.ofNat d.size] ++
    d.keys.data.toList ++ bytes 8 d.slot.toNat ++ bytes 8 s.round.toNat ++ s.command.data.toList

def choice (s : Subject) : Choice ByteArray := ⟨s.round.toNat, s.command⟩

def statements (s : Subject) (signers : ByteArray) : List (Statement s.stage ByteArray) :=
  signers.data.toList.map fun p => ⟨p.toNat, s.choice⟩

/-- Compare the bytes the host authenticated. The signers can share a
body only if they signed the same statement in this drawing. -/
def check (s : Subject) (payload signers : ByteArray) : Bool :=
  s.valid && decide (s.body = payload.data.toList) &&
    decide (signers.data.toList.Pairwise (· < ·)) &&
    s.drawing.roster.matches s.choice (s.statements signers)

end Subject

/-- A learner needs 2b votes. The host checks the signatures on
`payload` followed by each corresponding byte of `signers`. -/
@[export quorumkit_lean_bpcon_decision]
def decision (group : ByteArray) (configuration : UInt64) (keys : ByteArray) (slot round : UInt64)
    (command payload signers : ByteArray) : Bool :=
  let drawing : Drawing := ⟨group, configuration, keys, slot⟩
  (Subject.mk drawing .vote round command).check payload signers

end QuorumKit.BPCon.Native
