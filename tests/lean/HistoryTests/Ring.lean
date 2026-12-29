import QuorumKit.Paxos.History.Ring

/-!
# Can C decide after B disappears?

A, B and C vote for Steve. Stop B after it saves. First lose the send
and try to skip B. Then deliver it after the restart. Only the second
path gives C the votes to announce Steve to D.
-/

namespace HistoryTests.Ring
open QuorumKit.Paxos QuorumKit.Paxos.Ring QuorumKit.Paxos.History
open QuorumKit.Paxos.History.Ring

private def group := Configuration.majority [0, 1, 2, 3, 4]
private def path : Route := ⟨"book", 1, [0, 1, 2], [3, 4]⟩
private def vote : Vote String := ⟨1, "Steve"⟩
private def start : World String := {}
private def promises : Replies String := [(0, {}), (1, {}), (2, {})]

example : path.valid "book" group = true := rfl
example : path.valid "card" group = false := rfl
example : path.valid "book" ⟨group.peers, 4, 2⟩ = false := rfl
example : ({ path with voters := [0, 1, 1] }).valid "book" group = false := rfl
example : ({ path with relays := [3, 0] }).valid "book" group = false := rfl
example : ({ path with relays := [3, 5] }).valid "book" group = false := rfl
example : ({ path with ballot := 2 }).valid "book" group = false := rfl
example : (start.disk 1).prepare "book" group 1 3 path = none := rfl
example : (start.disk 3).prepare "book" group 3 0 path = none := rfl

private def prepare (route : Route) (world : World String) (peer : Peer) :=
  let disk := world.disk peer
  world.pin group peer route ((disk.prepare "book" group peer 0 route).getD disk)

private def a := prepare path start 0
private def b := prepare path a 1
private def c := prepare path b 2
private def ready := c.enter 0 (.leading 1 promises)

private theorem prepared : Run "book" group ready := by
  have init : Run "book" group start := .start rfl
  have one : Run "book" group a := .prepare init path 0 _ (.inl rfl) rfl
  have two : Run "book" group b := .prepare one path 1 _ (.inr List.mem_cons_self) rfl
  have three : Run "book" group c := .prepare two path 2 _ (.inr List.mem_cons_self) rfl
  refine .freeze three path promises rfl rfl rfl rfl ?_
  intro row sent
  simp [promises] at sent
  rcases sent with rfl | rfl | rfl <;> exact List.mem_cons_self

private def packet (passed : List Peer) : Packet String := ⟨path, 0, 1, vote, passed⟩

private def save (world : World String) (peer : Peer) (incoming : Packet String) :=
  let disk := world.disk peer
  let next := disk.advance "book" group peer incoming.passed.getLast? incoming
  let (image, out) := next.getD (disk, incoming)
  world.save peer image out

private def sent := save ready 0 (packet [])
private def stopped := (save sent 1 (packet [0])).enter 1 .idle
private def afterVote := save stopped 2 (packet [0, 1])

private theorem afterCrash : Run "book" group stopped := by
  have firstVote : Run "book" group sent := .issue prepared path promises "Steve" vote _ _ rfl rfl rfl
  have second : Run "book" group (save sent 1 (packet [0])) :=
    .forward firstVote 1 0 (packet [0]) _ _ List.mem_cons_self rfl
  exact .restart second 1

-- A still owns ballot one. C needs B's packet, including after restart.
example : (stopped.disk 2).advance "book" group 2 (some 0) (packet [0]) = none := rfl
example : (stopped.disk 2).advance "book" group 2 (some 0) (packet [0, 1]) = none := rfl
example : (stopped.disk 2).advance "book" group 2 (some 1) (packet [1, 1]) = none := rfl
example : (stopped.disk 2).advance "book" group 2 (some 1)
    { packet [0, 1] with owner := 1 } = none := rfl
example : (stopped.disk 2).advance "book" group 2 (some 1)
    { packet [0, 1] with slot := 2 } = none := rfl
example : (stopped.disk 1).advance "book" group 1 (some 0)
    { packet [0] with vote := ⟨1, "Shirley"⟩ } = none := rfl
example : (stopped.disk 1).advance "book" group 1 (some 0)
    { packet [0] with route := { path with relays := [4, 3] } } = none := rfl

-- A duplicate repeats the same two names on the packet.
example : ((stopped.disk 1).advance "book" group 1 (some 0) (packet [0])).map Prod.snd =
    some (packet [0, 1]) := rfl
example : (packet [0, 1]).complete "book" group 1 = false := rfl

private theorem finished : Run "book" group afterVote :=
  .forward afterCrash 2 1 (packet [0, 1]) _ _ List.mem_cons_self rfl

private def receipt := packet [0, 1, 2]

example : finished.sound.reached.execution.Chosen 1 vote :=
  finished.chosen (peer := 2) (packet := receipt) List.mem_cons_self rfl

-- The final voter announces. D and E only carry the news.
private theorem heard : Notice "book" group afterVote receipt 4 :=
  .relay (.relay (.announce 2 List.mem_cons_self rfl) 3 rfl) 4 rfl

example : finished.sound.reached.execution.Chosen 1 vote := heard.chosen finished

example : receipt.notice "book" group 0 4 = true := rfl
example : receipt.notice "book" group 1 0 = true := rfl
example : receipt.notice "book" group 2 1 = false := rfl
example : receipt.notice "book" group 4 2 = false := rfl
example : (packet [0, 1]).notice "book" group 3 2 = false := rfl

-- Try a new voting segment. A reports its old vote in the new ballot.
private def other : Route := ⟨"book", 6, [0, 3, 4], [2]⟩
private def replies : List (Promise String) :=
  [⟨0, 6, (afterVote.disk 0).acceptor.accepted 1⟩, ⟨3, 6, none⟩, ⟨4, 6, none⟩]

example : other.select "book" group replies "Shirley" = some ⟨6, "Steve"⟩ := rfl
example : other.select "book" group replies.reverse "Shirley" = none := rfl
example : (afterVote.disk 0).prepare "book" group 0 0 { other with ballot := 1 } = none := rfl

-- Change the route while C's decision is in flight. The new path
-- leaves B out. All five desks still belong to the same group.
private def opening := prepare other afterVote 0
private def d := prepare other opening 3
private def e := prepare other d 4
private def table : Replies String := [(0, (afterVote.disk 0).acceptor), (3, {}), (4, {})]
private def leader := e.enter 0 (.leading 6 table)

private theorem takeover : Run "book" group leader := by
  have one : Run "book" group opening := .prepare finished other 0 _ (.inl rfl) rfl
  have two : Run "book" group d := .prepare one other 3 _ (.inr List.mem_cons_self) rfl
  have three : Run "book" group e := .prepare two other 4 _ (.inr List.mem_cons_self) rfl
  refine .freeze three other table rfl rfl rfl rfl ?_
  intro row present
  simp [table] at present
  rcases present with rfl | rfl | rfl <;> exact List.mem_cons_self

private def recovered : Vote String := ⟨6, "Steve"⟩
private def retry (passed : List Peer) : Packet String := ⟨other, 0, 1, recovered, passed⟩

private def secondA := save leader 0 (retry [])
private def secondD := save secondA 3 (retry [0])
private def done := save secondD 4 (retry [0, 3])

private theorem both : Run "book" group done := by
  have issued : Run "book" group secondA := .issue takeover other table "Shirley" recovered _ _ rfl rfl rfl
  have next : Run "book" group secondD :=
    .forward issued 3 0 (retry [0]) _ _ List.mem_cons_self rfl
  exact .forward next 4 3 (retry [0, 3]) _ _ List.mem_cons_self rfl

example : (secondA.disk 3).advance "book" group 3 (some 0) (packet [0]) = none := rfl

-- E can announce the new decision. The delayed one from C still counts.
example : vote.value = recovered.value := by
  have earlier := both.chosen (peer := 2) (packet := receipt) (by decide) rfl
  have later := both.chosen (peer := 4) (packet := retry [0, 3, 4]) List.mem_cons_self rfl
  exact both.sound.reached.execution.agreement earlier later

end HistoryTests.Ring
