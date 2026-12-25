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

def Drawing.valid (d : Drawing) : Bool :=
  decide (0 < d.group.size ∧ d.group.size ≤ 255 ∧ d.keys.size = 32 * d.size ∧ d.size ≤ 64 ∧
    0 < d.configuration ∧ 0 < d.slot) && d.roster.valid

/-- Most significant byte first. -/
def Subject.bytes : Nat → Nat → List UInt8
  | 0, _ => []
  | n + 1, x => Subject.bytes n (x / 256) ++ [UInt8.ofNat x]

/-- Keep the drawing and the message kind under every signature. -/
def Drawing.message (d : Drawing) (kind : UInt8) (round : UInt64) (fields : List UInt8) : List UInt8 :=
  "QuorumKit/BPCon/1/voter/".toUTF8.data.toList ++ [kind, UInt8.ofNat d.group.size] ++
    d.group.data.toList ++ Subject.bytes 8 d.configuration.toNat ++ [UInt8.ofNat d.size] ++
    d.keys.data.toList ++ Subject.bytes 8 d.slot.toNat ++ Subject.bytes 8 round.toNat ++ fields

namespace Subject

def valid (s : Subject) : Bool :=
  s.drawing.valid && decide (0 < s.round ∧ s.command.size ≤ 1024)

def kind : Stage → UInt8
  | .approval => 1
  | .vote => 2

def body (s : Subject) : List UInt8 :=
  s.drawing.message (kind s.stage) s.round s.command.data.toList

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

/-! ## Which zero belongs to Steve?

A promised ballot three. Its last vote was for `Steve` followed by a
zero. The first approval on the page has a ballot that starts with seven
zeros. Give each name its own length so the reader knows where to stop.
-/

/-- A 1b carries the vote and all the approvals on disk at promise time.
A shop can admit up to sixteen different names in this profile. -/
structure Answer where
  drawing : Drawing
  row : Report ByteArray
  deriving DecidableEq

namespace Answer

def entries (a : Answer) := a.row.vote.toList ++ a.row.approvals

def fits (v : Choice ByteArray) : Prop :=
  0 < v.ballot ∧ v.ballot < UInt64.size ∧ v.name.size ≤ 1024

instance (v : Choice ByteArray) : Decidable (fits v) := by
  unfold fits
  infer_instance

def valid (a : Answer) : Bool :=
  a.drawing.valid && decide (a.row.peer < a.drawing.size ∧ 0 < a.row.ballot ∧
    a.row.ballot < UInt64.size ∧ a.row.approvals.length ≤ 16) &&
    decide (∀ v ∈ a.entries, fits v) && a.row.valid a.row.ballot

def encode : List (Choice ByteArray) → List UInt8
  | [] => []
  | v :: rest => Subject.bytes 8 v.ballot ++ Subject.bytes 2 v.name.size ++
      v.name.data.toList ++ encode rest

/-- One byte tells the reader whether the first entry is a vote.
The remaining entries are approvals in the order the voter saved them,
newest first. The last byte under the signature names the voter. -/
def body (a : Answer) : List UInt8 :=
  a.drawing.message 3 (UInt64.ofNat a.row.ballot)
    (a.row.vote.isSome.toUInt8 :: encode a.entries)

def check (a : Answer) (payload : ByteArray) : Bool :=
  a.valid && decide (a.body = payload.data.toList)

end Answer
end QuorumKit.BPCon.Native
