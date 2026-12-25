import QuorumKit.BPCon.Native.Encoding

/-!
# Did A vote before it lost power?

A promised ballot two, then voted for Steve in two. Its disk can hold
both entries. A report for ballot two must describe the older votes at
promise time. Give each record its own kind and its own ballot check.
See Lamport, *Byzantizing Paxos by Refinement*, §5.
-/

namespace QuorumKit.BPCon.Native

/-- The trusted store binds this voter to its latest complete image.
The host must rule out rollback before it calls the reader. -/
structure Image where
  drawing : Drawing
  peer : UInt8
  disk : Disk ByteArray
  deriving DecidableEq

namespace Image

def entries (i : Image) := i.disk.vote.toList ++ i.disk.approvals

def valid (i : Image) : Bool :=
  i.drawing.valid && decide (i.peer.toNat < i.drawing.size ∧ i.disk.floor < UInt64.size ∧
    i.disk.approvals.length ≤ 16) &&
    decide (∀ v ∈ i.entries, Answer.fits v ∧ v.ballot ≤ i.disk.floor) &&
    decide (i.disk.approvals.map Choice.name).Nodup &&
    decide ((i.disk.approvals.map Choice.ballot).Pairwise (· > ·))

/-- Kind four stays on disk. Put the owner and the approval count
first. Losing the last approval must leave an incomplete record. -/
def bytes (i : Image) : ByteArray :=
  let body := i.drawing.message 4 (UInt64.ofNat i.disk.floor)
    (i.disk.vote.isSome.toUInt8 :: Answer.encode i.entries)
  ⟨(i.peer :: UInt8.ofNat i.disk.approvals.length :: body).toArray⟩

end Image

namespace Record

private def number (data : ByteArray) (pos width : Nat) : Option Nat := do
  let mut value := 0
  for i in [pos:pos + width] do
    let byte ← data[i]?
    value := 256 * value + byte.toNat
  return value

private def entry (data : ByteArray) (pos : Nat) : Option (Choice ByteArray × Nat) := do
  let ballot ← number data pos 8
  let count ← number data (pos + 8) 2
  let start := pos + 10
  guard (count ≤ 1024 ∧ start + count ≤ data.size)
  return (⟨ballot, data.extract start (start + count)⟩, start + count)

/-- Stop after sixteen approvals even if the source sends more. -/
private def approvals (data : ByteArray) (pos : Nat) : Nat → Option (List (Choice ByteArray))
  | 0 => if pos = data.size then some [] else none
  | n + 1 => do
    if pos = data.size then return []
    let (v, next) ← entry data pos
    return v :: (← approvals data next n)

/-- Use the expected group and fingerprints to locate the ballot. This first
pass only proposes fields. Each caller rebuilds and compares the whole
record, including the header it skipped here. -/
private def fields (d : Drawing) (data : ByteArray) : Option (Disk ByteArray) := do
  let pos := 24 + 2 + d.group.size + 8 + 1 + d.keys.size + 8
  guard (data.size ≤ pos + 9 + 17 * (10 + 1024))
  let floor ← number data pos 8
  let flag ← data[pos + 8]?
  let start := pos + 9
  if flag = 0 then
    return ⟨floor, none, ← approvals data start 16⟩
  guard (flag = 1)
  let (vote, next) ← entry data start
  return ⟨floor, some vote, ← approvals data next 16⟩

end Record

/-- The host checks both signatures on `payload` followed by `peer`.
Read a report only if it passes the check for the expected drawing. -/
def Answer.read (d : Drawing) (peer : UInt8) (payload : ByteArray) : Option (Report ByteArray) := do
  let fields ← Record.fields d payload
  let row : Report ByteArray := ⟨peer.toNat, fields.floor, fields.vote, fields.approvals⟩
  guard ((Answer.mk d row).check payload)
  return row

/-- A missing image cannot stand in for a new voter. -/
def Image.read (d : Drawing) (peer : UInt8) (data : ByteArray) : Option (Disk ByteArray) := do
  -- Owner, count, header, vote flag and up to seventeen entries.
  guard (2 ≤ data.size ∧ data.size ≤ 2 + 51 + 255 + 64 * Drawing.fingerprintBytes + 1 + 17 * (10 + 1024))
  let disk ← Record.fields d (data.extract 2 data.size)
  let image : Image := ⟨d, peer, disk⟩
  guard (image.valid && decide (image.bytes = data))
  return disk

end QuorumKit.BPCon.Native
