import QuorumKit.Zab.History.Packet

/-!
# What if the packet says 258 and the transaction says 259?

Try changing just one copy of the zxid. Cut all three records at every
byte. The data and authinfo fields distinguish null from an empty list.
-/

namespace HistoryTests.ZabPackets
open QuorumKit.Zab

private def id : Zxid := ⟨7, 258⟩
private def number : ByteArray := ⟨#[0, 0, 0, 7, 0, 0, 1, 2]⟩
private def absent : ByteArray := ⟨#[255, 255, 255, 255]⟩
private def zeros (n : Nat) : ByteArray := ⟨Array.replicate n 0⟩

private def header := zeros 12 ++ number ++ zeros 12
private def proposal : ByteArray :=
  ⟨#[0, 0, 0, 2]⟩ ++ number ++ ⟨#[0, 0, 0, 32]⟩ ++ header ++ absent
private def ack : ByteArray := ⟨#[0, 0, 0, 3]⟩ ++ number ++ absent ++ absent
private def commit : ByteArray := ⟨#[0, 0, 0, 4]⟩ ++ number ++ absent ++ absent

#guard Packet.decode proposal = some (.proposal ⟨id, header⟩)
#guard Packet.decode ack = some (.ack id)
#guard Packet.decode commit = some (.commit id)

#guard [proposal, ack, commit].all fun data =>
  (Packet.decode (data.push 0)).isNone &&
    (Packet.decode (data.set! 3 5)).isNone &&
    (Packet.decode (data.set! 4 128)).isNone &&
    (Packet.decode (data.set! 15 0)).isNone &&
    (Packet.decode (data.extract 0 (data.size - 4) ++ zeros 4)).isNone &&
    (List.range data.size).all fun n => (Packet.decode (data.extract 0 n)).isNone

#guard Packet.decode (proposal.set! 11 3) = none
#guard Packet.decode (proposal.set! 35 3) = none
#guard Packet.decode (proposal.set! 3 4) = none
#guard Packet.decode (ack.extract 0 12 ++ zeros 4 ++ absent) = none
#guard Packet.decode (commit.set! 3 2) = none
#guard (Packet.proposal ⟨id, header.extract 0 31⟩).encode = none
#guard (Packet.proposal ⟨⟨7, 259⟩, header⟩).encode = none
#guard (Packet.ack ⟨7, 0⟩).encode = none
#guard (Packet.commit ⟨7, 0xffffffff⟩).encode = none

private def full := header ++ zeros (0xfffff - 32)
#guard (Packet.proposal ⟨id, full⟩).encode.bind Packet.decode = some (.proposal ⟨id, full⟩)
#guard (Packet.proposal ⟨id, full.push 0⟩).encode = none

end HistoryTests.ZabPackets
