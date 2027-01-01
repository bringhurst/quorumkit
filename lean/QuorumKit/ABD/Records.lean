import QuorumKit.ABD.Replica
import QuorumKit.Foundation.BigEndian

/-!
# Which door owns this number?

B copies Steve from A to C. B owns the request and A owns the tag.
C checks the sender against B's packet and the writer against A's tag.
Put the same config name, policy, encoding and initial bytes on every disk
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

def valid (config : Register) (peer : Nat) : Bool :=
  decide (peer < config.size ∧ config.size ≤ 64 ∧
    0 < config.name.size ∧ config.name.size ≤ 255 ∧
    0 < config.encoding.size ∧ config.encoding.size ≤ 255 ∧ config.initial.size ≤ 65536) &&
  match config.writers with
  | .single writer => decide (writer < config.size)
  | .multi => true

def site (config : Register) (peer : Nat) : Site :=
  ⟨peer, Group.majority (List.range config.size), config.writers⟩

end Register

namespace Record
open Foundation.BigEndian (bytes read)

def word (n : Nat) : ByteArray := (bytes 8 n).toByteArray

def field (data : ByteArray) : ByteArray := (bytes 4 data.size).toByteArray ++ data

def header (config : Register) (peer : Nat) (format : String) : ByteArray :=
  let writer := match config.writers with
    | .single p => p
    | .multi => 2^64 - 1
  field format.toUTF8 ++ field config.name ++ word config.size ++ word writer ++
    field config.encoding ++ field config.initial ++ word peer

/-- Catch accidental changes to a disk image. The host checks freshness.
Use Adler-32 from RFC 1950, §2.2, in the last eight bytes. -/
def checksum (data : ByteArray) : ByteArray :=
  -- Pass both sums in registers. A pair on the heap costs a reference
  -- count check at every byte, even for a single uninterrupted scan.
  let rec loop (i : Nat) (a b : UInt32) : UInt32 :=
    if h : i < data.size then
      let next := (a + data[i].toUInt32) % 65521
      loop (i + 1) next ((b + next) % 65521)
    else (b <<< 16) ||| a
  termination_by data.size - i

  word (loop 0 1 0).toNat

def tag (t : Tag) : ByteArray := word t.counter ++ word t.writer

/-- Write the length before appending the value. A full register can
carry 64 KiB. Avoid copying those bytes into a field and then a cell
before adding them to the packet or image. -/
def appendCell (out : ByteArray) (c : Cell ByteArray) : ByteArray :=
  out ++ tag c.tag ++ (bytes 4 c.value.size).toByteArray ++ c.value

def image (config : Register) (peer : Nat) (disk : Disk ByteArray) : ByteArray :=
  let start := header config peer "AbdDisk1" ++ word disk.generation ++
    word disk.sequence ++ word disk.reserved
  let body := appendCell start disk.cell

  body ++ checksum body

def packet (config : Register) (sender : Nat) (message : Message ByteArray) : ByteArray :=
  let start (kind : UInt8) (id : Request) :=
    (header config sender "Abd1").push kind ++ word id.owner ++ word id.sequence
  match message with
  | .query id => start 1 id
  | .report id c => appendCell (start 2 id) c
  | .copy id c => appendCell (start 3 id) c
  | .ack id requested saved => start 4 id ++ tag requested ++ tag saved

def readTag (data : ByteArray) (pos : Nat) : Option Tag := do
  return ⟨← read data pos 8, ← read data (pos + 8) 8⟩

/-- The name ends just before the checksum on disk and at the end of a
packet. Rebuilding the entire record checks its four-byte length. -/
def readCell (config : Register) (data : ByteArray) (pos stop : Nat) : Option (Cell ByteArray) := do
  let t ← readTag data pos
  let start := pos + 20
  guard (start ≤ stop ∧ stop ≤ start + 65536)
  let value := data.extract start stop
  guard (t.counter ≠ 0 ∨ value = config.initial)
  return ⟨t, value⟩

/-- Read the latest generation named by the store. Rebuild the header
from the caller's register and peer. A failed read stops this peer. -/
def recover (config : Register) (peer generation : Nat) (data : ByteArray) : Option (Replica ByteArray) := do
  let pos := (header config peer "AbdDisk1").size
  let sequence ← read data (pos + 8) 8
  let reserved ← read data (pos + 16) 8
  let saved ← readCell config data (pos + 24) (data.size - 8)
  let disk : Disk ByteArray := ⟨generation, sequence, reserved, saved⟩

  let boot ← Replica.reopen (config.site peer) disk
  guard (image config peer disk = data)
  return boot

private def parse (config : Register) (data : ByteArray) (pos : Nat) : Option (Message ByteArray) := do
  let kind ← data[pos]?
  let id := Request.mk (← read data (pos + 1) 8) (← read data (pos + 9) 8)
  let start := pos + 17
  match kind with
  | 1 => return .query id
  | 2 => return .report id (← readCell config data start data.size)
  | 3 => return .copy id (← readCell config data start data.size)
  | 4 => return .ack id (← readTag data start) (← readTag data (start + 16))
  | _ => none

/-- Use the sender authenticated by the host. `Replica.receive` checks
who owns the request and which writers can issue the tag. -/
def decode (config : Register) (sender : Nat) (data : ByteArray) : Option (Message ByteArray) := do
  let message ← parse config data (header config sender "Abd1").size
  guard (packet config sender message = data)
  return message

end Record
end QuorumKit.ABD
