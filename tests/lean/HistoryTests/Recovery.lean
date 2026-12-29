import QuorumKit.Paxos.History

/-!
# Can E reuse slot one after a week away?

Count votes for Alice's fee from A onward. Count promises from E back
toward A. Only one voter appears on both lists. Ask for its promise
on each side of the save that closes slot one.
-/

namespace HistoryTests.Recovery
open QuorumKit.Paxos QuorumKit.Paxos.History

private def peers : List Peer := [0, 1, 2, 3, 4]
private def groups : List Configuration :=
  [⟨peers, 3, 3⟩, ⟨peers, 4, 2⟩, ⟨peers, 5, 1⟩]

private def emptyBook : Checkpoint (List String) := ⟨0, []⟩
private def paid : Checkpoint (List String) := ⟨1, ["Alice"]⟩
private def leader : Compact (Option String) (List String) := ⟨emptyBook, { promised := 5 }⟩

-- Drop A's second accept on its way to the other voters. With 5/1,
-- A itself must reply, so E sees the second command too.
private def voter (peer : Peer) : Acceptor (Option String) :=
  { promised := 1, accepted := fun s =>
      if s = 1 then some ⟨1, some "Alice"⟩
      else if s = 2 ∧ peer = 0 then some ⟨1, some "Carol"⟩
      else if s = 3 then some ⟨1, some "Dave"⟩
      else none }

private def table (group : Configuration) : Replies (Option String) :=
  (peers.reverse.take group.prepareCount).map fun peer =>
    (peer, if peer ∈ peers.take group.acceptCount then voter peer else {})

private def check (group : Configuration) : Bool :=
  let rows := table group
  let early := offers rows (fun _ => emptyBook) 5
  let late := offers rows (fun p => if p ∈ peers.take group.acceptCount then paid else emptyBook) 5
  let ready := leader.install paid
  let second := if group.prepareCount = 5 then some "Carol" else none

  -- Ignore the cut. All the votes for Alice disappear from E's table.
  let unsafeChoice := propose group 5 (Offer.project late 1) (some "Bob")
  let preempted := leader.prepare 6

  group.valid &&
    group.hasAcceptQuorum (peers.take group.acceptCount) &&
    leader.select group 5 early 1 (some "Bob") == some ⟨5, some "Alice"⟩ &&
    unsafeChoice == some ⟨5, some "Bob"⟩ &&
    (leader.select group 5 late 2 none).isNone &&
    (ready.select group 5 late 1 (some "Bob")).isNone &&
    ready.select group 5 late 2 none == some ⟨5, second⟩ &&
    ready.select group 5 late 3 none == some ⟨5, some "Dave"⟩ &&
    (preempted.bind fun disk => (disk.install paid).select group 5 late 3 none).isNone

example : groups.all check = true := by decide

-- B replies first with both receipts. A's copy has just Alice. Give A
-- both receipts too. Which peer should C ask in each case?
example : Native.checkpointSource 0 #[1, 2, 0] = 1 := by decide
example : Native.checkpointSource 0 #[2, 2, 0] = 0 := by decide
example : Native.checkpointSource 2 #[1, 2, 0] = 3 := by decide

-- A later local checkpoint can close more slots than any promise did.
private def ahead := leader.install ⟨3, ["Alice", "Dave"]⟩
private def group := Configuration.majority peers
private def rows := offers (table group) (fun _ => emptyBook) 5

example : ahead.select group 5 rows 3 none = none := by decide
example : leader.select group 5 (rows.take 2 ++ rows.take 2) 1 (some "Bob") = none := by decide
example : leader.select group 5 (offers (table group) (fun _ => emptyBook) 4) 1 none = none := by decide

end HistoryTests.Recovery
