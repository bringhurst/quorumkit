import QuorumKit.Paxos.Ring

/-!
# Can B forward the same name after a crash?

A sends Steve twice. B needs to know whether Steve matches the bytes
on disk. The host compares them and keeps the bytes. Use `true` for
the incoming name and the result of that comparison for the old name.

Each call concerns one group. The host checks its name before passing
the route. Split the first majority from the relays in voting order.
See Ring Paxos, §4.3, Algorithm 3.
-/

namespace QuorumKit.Paxos.Native.Ring
open QuorumKit.Paxos.Ring

def group (size : UInt64) : Configuration :=
  Configuration.majority ((List.range size.toNat).map UInt64.ofNat)

private def peers (bytes : ByteArray) : List Peer := bytes.data.toList.map UInt8.toUInt64

@[export quorumkit_lean_ring_route]
def route (size ballot : UInt64) (path : ByteArray) : Route :=
  let voters := size.toNat / 2 + 1
  let ids := peers path
  ⟨"group", ballot, ids.take voters, ids.drop voters⟩

@[export quorumkit_lean_ring_packet]
def packet (path : Route) (owner slot ballot : UInt64) (passed : ByteArray) : Packet Bool :=
  ⟨path, owner, slot.toNat, ⟨ballot, true⟩, peers passed⟩

@[export quorumkit_lean_ring_valid]
def valid (size : UInt64) (path : Route) : Bool :=
  path.valid "group" (group size)

@[export quorumkit_lean_ring_prepare]
def prepare (size peer sender promised : UInt64) (path : Route) : Bool :=
  let disk : Disk Bool := { acceptor := { promised } }
  (disk.prepare "group" (group size) peer sender path).isSome

/-- The host passes the path and ballot from the saved promise. A zero
previous ballot means this voter has never accepted a name. -/
@[export quorumkit_lean_ring_advance]
def advance (size peer sender previous : UInt64) (same : Bool) (pin : Route)
    (incoming : Packet Bool) : Bool :=
  let predecessor := if sender == UInt64.ofNat (UInt64.size - 1) then none else some sender
  let old := if previous == 0 then none else some (Vote.mk previous same)
  let disk : Disk Bool := ⟨⟨pin.ballot, fun _ => old⟩, some pin⟩
  (disk.advance "group" (group size) peer predecessor incoming).isSome

@[export quorumkit_lean_ring_complete]
def complete (size peer : UInt64) (incoming : Packet Bool) : Bool :=
  incoming.complete "group" (group size) peer

@[export quorumkit_lean_ring_notice]
def notice (size peer sender : UInt64) (incoming : Packet Bool) : Bool :=
  incoming.notice "group" (group size) peer sender

end QuorumKit.Paxos.Native.Ring
