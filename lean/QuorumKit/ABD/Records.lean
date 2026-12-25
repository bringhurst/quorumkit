import QuorumKit.ABD.Replica
import QuorumKit.Foundation.BigEndian

/-!
# Which door owns this number?

B copies Steve from A to C. B owns the request and A owns the tag.
C checks the sender against B's packet and the writer against A's tag.
Put the same shop name, policy, encoding and initial bytes on every disk
and packet. A disk names the local peer in place of the sender.
-/

namespace QuorumKit.ABD

structure Register where
  name : ByteArray
  size : Nat
  writers : Writers
  encoding : ByteArray
  initial : ByteArray
  deriving DecidableEq

namespace Register

def valid (shop : Register) (peer : Nat) : Bool :=
  decide (peer < shop.size ∧ shop.size ≤ 64 ∧
    0 < shop.name.size ∧ shop.name.size ≤ 255 ∧
    0 < shop.encoding.size ∧ shop.encoding.size ≤ 255 ∧ shop.initial.size ≤ 65536) &&
  match shop.writers with
  | .single writer => decide (writer < shop.size)
  | .multi => true

def site (shop : Register) (peer : Nat) : Site :=
  ⟨peer, Group.majority (List.range shop.size), shop.writers⟩

end Register

namespace Record
open Foundation.BigEndian (bytes read)

def word (n : Nat) : ByteArray := (bytes 8 n).toByteArray

def field (data : ByteArray) : ByteArray := (bytes 4 data.size).toByteArray ++ data

def header (shop : Register) (peer : Nat) (format : String) : ByteArray :=
  let writer := match shop.writers with
    | .single p => p
    | .multi => 2^64 - 1
  field format.toUTF8 ++ field shop.name ++ word shop.size ++ word writer ++
    field shop.encoding ++ field shop.initial ++ word peer

/-- Catch accidental changes to a disk image. The host checks freshness.
Use Adler-32 from RFC 1950, §2.2, in the last eight bytes. -/
def checksum (data : ByteArray) : ByteArray := Id.run do
  let mut a : UInt32 := 1
  let mut b : UInt32 := 0
  for byte in data do
    a := (a + byte.toUInt32) % 65521
    b := (b + a) % 65521
  return word ((b <<< 16) ||| a).toNat

def tag (t : Tag) : ByteArray := word t.counter ++ word t.writer

def cell (c : Cell ByteArray) : ByteArray := tag c.tag ++ field c.value

def image (shop : Register) (peer : Nat) (disk : Disk ByteArray) : ByteArray :=
  let body := header shop peer "AbdDisk1" ++ word disk.generation ++ word disk.sequence ++
    word disk.reserved ++ cell disk.cell
  body ++ checksum body

def packet (shop : Register) (sender : Nat) (message : Message ByteArray) : ByteArray :=
  let start (kind : UInt8) (id : Request) :=
    (header shop sender "Abd1").push kind ++ word id.owner ++ word id.sequence
  match message with
  | .query id => start 1 id
  | .report id c => start 2 id ++ cell c
  | .copy id c => start 3 id ++ cell c
  | .ack id requested saved => start 4 id ++ tag requested ++ tag saved

def readTag (data : ByteArray) (pos : Nat) : Option Tag := do
  return ⟨← read data pos 8, ← read data (pos + 8) 8⟩

/-- The name ends just before the checksum on disk and at the end of a
packet. Rebuilding the entire record checks its four-byte length. -/
def readCell (shop : Register) (data : ByteArray) (pos stop : Nat) : Option (Cell ByteArray) := do
  let t ← readTag data pos
  let start := pos + 20
  guard (start ≤ stop ∧ stop ≤ start + 65536)
  let value := data.extract start stop
  guard (t.counter ≠ 0 ∨ value = shop.initial)
  return ⟨t, value⟩

/-- Read the latest generation named by the store. Rebuild the header
from the caller's register and peer. A failed read stops this peer. -/
def recover (shop : Register) (peer generation : Nat) (data : ByteArray) : Option (Replica ByteArray) := do
  let pos := (header shop peer "AbdDisk1").size
  let sequence ← read data (pos + 8) 8
  let reserved ← read data (pos + 16) 8
  let saved ← readCell shop data (pos + 24) (data.size - 8)
  let disk : Disk ByteArray := ⟨generation, sequence, reserved, saved⟩

  let boot ← Replica.reopen (shop.site peer) disk
  guard (image shop peer disk = data)
  return boot

private def parse (shop : Register) (data : ByteArray) (pos : Nat) : Option (Message ByteArray) := do
  let kind ← data[pos]?
  let id := Request.mk (← read data (pos + 1) 8) (← read data (pos + 9) 8)
  let start := pos + 17
  match kind with
  | 1 => return .query id
  | 2 => return .report id (← readCell shop data start data.size)
  | 3 => return .copy id (← readCell shop data start data.size)
  | 4 => return .ack id (← readTag data start) (← readTag data (start + 16))
  | _ => none

/-- Use the sender authenticated by the host. `Replica.receive` checks
who owns the request and which writers can issue the tag. -/
def decode (shop : Register) (sender : Nat) (data : ByteArray) : Option (Message ByteArray) := do
  let message ← parse shop data (header shop sender "Abd1").size
  guard (packet shop sender message = data)
  return message

end Record
end QuorumKit.ABD
