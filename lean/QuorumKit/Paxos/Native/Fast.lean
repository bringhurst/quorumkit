import QuorumKit.Paxos.Fast

/-!
# Did A and C vote for the same name?

A and C both report Steve. B reports Shirley in the same fast round.
If we gave each name its voter's number, we'd see three different
names. Pass the command bytes through recovery, then tell the host
where it can find a copy. See Lamport, *Fast Paxos*, Figure 2.
-/

namespace QuorumKit.Paxos.Native.Fast

open QuorumKit.Paxos.Fast

@[export quorumkit_lean_fast_group]
def rules (size prepares classic fast : UInt64) : Quorums :=
  let peers := (List.range size.toNat).map UInt64.ofNat
  ⟨⟨peers, prepares.toNat, classic.toNat⟩, fast.toNat⟩

@[export quorumkit_lean_fast_valid]
def valid (q : Quorums) : Bool := q.valid

@[export quorumkit_lean_fast_is_fast]
def isFast (round : Ballot) : Bool := kind round == .fast

@[export quorumkit_lean_fast_next_round]
def nextRound (size peer floor : UInt64) (fast : Bool) : Ballot :=
  QuorumKit.Paxos.Fast.nextRound size.toNat peer.toNat floor (if fast then .fast else .classic)

@[export quorumkit_lean_fast_prepare]
def prepare (q : Quorums) (peer sender promised round : UInt64) : Bool :=
  let disk : Acceptor Unit := { promised }
  (q.prepare peer sender round disk).isSome

@[export quorumkit_lean_fast_vote]
def vote (round : UInt64) (command : ByteArray) : Option (Vote ByteArray) :=
  if round == 0 then none else some ⟨round, command⟩

@[export quorumkit_lean_fast_promise]
def promise (peer round : UInt64) (previous : Option (Vote ByteArray)) : Promise ByteArray :=
  ⟨peer, round, previous⟩

/-- Rows 0 through 63 belong to promise replies. The host can also use
its own command or let applicants send directly. -/
def source (replies : List (Promise ByteArray)) (fresh : Option ByteArray)
    (result : Option (Permission ByteArray)) : UInt64 :=
  match result with
  | none => 66
  | some .free => 65
  | some (.only name) =>
    if fresh = some name then 64
    else
      match replies.findIdx? (fun r => decide (r.accepted.map Vote.value = some name)) with
      | some i => UInt64.ofNat i
      | none => 66

@[export quorumkit_lean_fast_invite]
def invite (q : Quorums) (owner round : UInt64) (answers : Array (Promise ByteArray))
    (fresh : Option ByteArray) : UInt64 :=
  source answers.toList fresh (q.invite owner round answers.toList fresh)

@[export quorumkit_lean_fast_cast]
def cast (q : Quorums) (peer sender promised : UInt64) (previous : Option (Vote ByteArray))
    (fixed : Option ByteArray) (round : UInt64) (command : ByteArray) : Bool :=
  let disk : Acceptor ByteArray := ⟨promised, fun _ => previous⟩
  let message := fixed.elim Permission.free Permission.only
  (q.cast peer sender disk message ⟨round, command⟩).isSome

/-- Each bit stands for an authenticated reply with the same round and
command. The host starts a new mask for each competing command. -/
@[export quorumkit_lean_fast_learned]
def learned (q : Quorums) (round mask : UInt64) : Bool :=
  let peers := q.classic.peers.filter fun peer => mask &&& ((1 : UInt64) <<< peer) != 0
  let proposal : Vote Unit := ⟨round, ()⟩
  q.learned proposal (peers.map (·, proposal))

end QuorumKit.Paxos.Native.Fast
