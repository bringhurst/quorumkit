import QuorumKit.Foundation.BigEndian
import QuorumKit.Zab.Broadcast

/-!
# Which zxid will B acknowledge?

A PROPOSAL has two copies of the transaction ID. `Follower.processPacket`
reads the ID inside the transaction. The leader looks up an ACK by the
ID on the packet. Reject a disagreement before handing B the proposal.

Use one complete Jute `QuorumPacket` from Apache ZooKeeper 3.10.0.
See `Leader.propose`, `SendAckRequestProcessor` and `Leader.commit`.
The caller checks the transaction contents and identifies the sender.
-/

namespace QuorumKit.Zab

inductive Packet where
  | proposal (tx : Transaction ByteArray)
  | ack (id : Zxid)
  | commit (id : Zxid)
  deriving DecidableEq

namespace Packet
open Foundation.BigEndian (bytes read)

def id : Packet → Zxid
  | .proposal tx => tx.id
  | .ack z | .commit z => z

def word (n : Nat) : ByteArray := (bytes 4 n).toByteArray

def readId (data : ByteArray) (start : Nat) : Option Zxid := do
  return ⟨← read data start 4, ← read data (start + 4) 4⟩

/-- A 32-byte TxnHeader starts with the client ID and request number.
The zxid follows at byte 12. Use the default `jute.maxbuffer` as our cap. -/
def valid (packet : Packet) : Bool :=
  packet.id.valid && match packet with
    | .proposal tx => decide (32 ≤ tx.value.size ∧ tx.value.size ≤ 0xfffff ∧
        readId tx.value 12 = some tx.id)
    | .ack _ | .commit _ => true

def kind : Packet → Nat
  | .proposal _ => 2
  | .ack _ => 3
  | .commit _ => 4

-- Jute writes -1 for a null buffer or vector. All three packets have
-- a null authinfo vector. Only the proposal carries a data buffer.
def body : Packet → ByteArray
  | .proposal tx => word tx.value.size ++ tx.value
  | .ack _ | .commit _ => word 0xffffffff

def encode (packet : Packet) : Option ByteArray :=
  if packet.valid then
    some (word packet.kind ++ word packet.id.epoch ++ word packet.id.counter ++
      packet.body ++ word 0xffffffff)
  else none

/-- Rebuild the whole record to check both lengths and the end of the packet. -/
def decode (data : ByteArray) : Option Packet := do
  guard (20 ≤ data.size ∧ data.size ≤ 20 + 0xfffff)
  let tag ← read data 0 4
  let z ← readId data 4

  let packet ← match tag with
    | 2 => some (proposal ⟨z, data.extract 16 (data.size - 4)⟩)
    | 3 => some (ack z)
    | 4 => some (commit z)
    | _ => none

  guard (packet.encode = some data)
  return packet

end Packet
end QuorumKit.Zab
