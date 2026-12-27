import QuorumKit.Paxos.History

/-!
# Can E sell slot one after a week away?

Start at A and count enough votes for Ada. Start at E and count enough
promises to take over. In each drawing just one voter answers E. Try
its reply before and after that voter saves the till.
-/

namespace HistoryTests.Recovery
open QuorumKit.Paxos QuorumKit.Paxos.History

private def peers : List Peer := [0, 1, 2, 3, 4]
private def groups : List Configuration :=
  [⟨peers, 3, 3⟩, ⟨peers, 4, 2⟩, ⟨peers, 5, 1⟩]

private def emptyTill : Checkpoint (List String) := ⟨0, []⟩
private def paid : Checkpoint (List String) := ⟨1, ["Ada"]⟩
private def leader : Compact (Option String) (List String) := ⟨emptyTill, { promised := 5 }⟩

-- Drop A's second accept on its way to the other voters. With 5/1,
-- A itself must reply, so E sees the second order too.
private def voter (peer : Peer) : Acceptor (Option String) :=
  { promised := 1, accepted := fun s =>
      if s = 1 then some ⟨1, some "Ada"⟩
      else if s = 2 ∧ peer = 0 then some ⟨1, some "Moon"⟩
      else if s = 3 then some ⟨1, some "Steve"⟩
      else none }

private def table (group : Configuration) : Replies (Option String) :=
  (peers.reverse.take group.prepareCount).map fun peer =>
    (peer, if peer ∈ peers.take group.acceptCount then voter peer else {})

private def check (group : Configuration) : Bool :=
  let rows := table group
  let early := offers rows (fun _ => emptyTill) 5
  let late := offers rows (fun p => if p ∈ peers.take group.acceptCount then paid else emptyTill) 5
  let ready := leader.install paid
  let second := if group.prepareCount = 5 then some "Moon" else none

  -- Ignore the cut. All the votes for Ada disappear from E's table.
  let unsafeChoice := propose group 5 (Offer.project late 1) (some "Bo")
  let preempted := leader.prepare 6

  group.valid &&
    group.hasAcceptQuorum (peers.take group.acceptCount) &&
    leader.select group 5 early 1 (some "Bo") == some ⟨5, some "Ada"⟩ &&
    unsafeChoice == some ⟨5, some "Bo"⟩ &&
    (leader.select group 5 late 2 none).isNone &&
    (ready.select group 5 late 1 (some "Bo")).isNone &&
    ready.select group 5 late 2 none == some ⟨5, second⟩ &&
    ready.select group 5 late 3 none == some ⟨5, some "Steve"⟩ &&
    (preempted.bind fun disk => (disk.install paid).select group 5 late 3 none).isNone

example : groups.all check = true := by decide

-- B replies first with both orders. A's copy has just Ada. Give A
-- both orders too. Which peer should C ask in each case?
example : Native.checkpointSource 0 #[1, 2, 0] = 1 := by decide
example : Native.checkpointSource 0 #[2, 2, 0] = 0 := by decide
example : Native.checkpointSource 2 #[1, 2, 0] = 3 := by decide

-- A later local checkpoint can close more slots than any promise did.
private def ahead := leader.install ⟨3, ["Ada", "Steve"]⟩
private def group := Configuration.majority peers
private def rows := offers (table group) (fun _ => emptyTill) 5

example : ahead.select group 5 rows 3 none = none := by decide
example : leader.select group 5 (rows.take 2 ++ rows.take 2) 1 (some "Bo") = none := by decide
example : leader.select group 5 (offers (table group) (fun _ => emptyTill) 4) 1 none = none := by decide

end HistoryTests.Recovery
