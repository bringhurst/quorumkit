import QuorumKit.ABD
import QuorumKit.ABD.Records

/-!
# Which name should Bo copy?

A reports Steve at tag seven. B reports Moon at tag six. Let the host
keep both names. Pass the tag and peer number through the query rule
and return the peer whose bytes Bo should send back.
-/

namespace QuorumKit.ABD.Native

def group (size queries copies : UInt64) : Group :=
  ⟨List.range size.toNat, queries.toNat, copies.toNat⟩

def tag (counter writer : UInt64) : Tag := ⟨counter.toNat, writer.toNat⟩

def request (owner sequence : UInt64) : Request := ⟨owner.toNat, sequence.toNat⟩

@[export quorumkit_lean_abd_valid]
def valid (size queries copies : UInt64) : Bool :=
  (group size queries copies).valid

/-- Zero signals exhaustion. The host must save a new counter before use. -/
@[export quorumkit_lean_abd_successor]
def successor (counter reserved : UInt64) : UInt64 :=
  let fresh := Tag.next (tag counter 0) reserved.toNat 0
  if fresh.counter < 2^63 then UInt64.ofNat fresh.counter else 0

/-- Keep, replace or stop on conflicting bytes for the same tag. -/
@[export quorumkit_lean_abd_install]
def install (stored owner counter writer : UInt64) (same : Bool) : UInt8 :=
  let disk : Cell Bool := ⟨tag stored owner, true⟩
  let incoming : Cell Bool := ⟨tag counter writer, same⟩
  match disk.install incoming with
  | none => 2
  | some saved => if saved.tag = disk.tag then 0 else 1

@[export quorumkit_lean_abd_report]
def report (peer owner sequence counter writer : UInt64) : Report UInt64 :=
  ⟨request owner sequence, peer.toNat, tag counter writer, peer⟩

/-- A peer number names the row to copy. `size` asks for more replies.
Reject a bad request or voter even when Bo has only one report. -/
@[export quorumkit_lean_abd_select]
def select (size queries copies owner sequence : UInt64) (reports : Array (Report UInt64)) : UInt64 :=
  let shop := group size queries copies
  let id := request owner sequence
  let answers := reports.toList

  match ABD.select shop id answers with
  | some best => best.cell.value
  | none =>
    if answers.all (·.request == id) && shop.eligible (answers.map (·.peer)) then size
    else 0xffff_ffff_ffff_ffff

@[export quorumkit_lean_abd_ack]
def ack (peer owner sequence counter writer floor source : UInt64) : Ack :=
  ⟨request owner sequence, peer.toNat, tag counter writer, tag floor source⟩

/-- Return the C status for success, invalid evidence or a short batch. -/
@[export quorumkit_lean_abd_acknowledged]
def acknowledged (size queries copies owner sequence counter writer : UInt64) (acks : Array Ack) : UInt8 :=
  let shop := group size queries copies
  let id := request owner sequence
  let wanted := tag counter writer
  let answers := acks.toList

  if ABD.acknowledged shop id wanted answers then 0
  else if shop.eligible (answers.map (·.peer)) && answers.all (Ack.confirms id wanted) then 2
  else 1

end QuorumKit.ABD.Native
