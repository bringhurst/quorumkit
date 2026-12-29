import QuorumKit.Paxos.History

/-!
# Does a recovered marker finish a new read?

The front desk saves Steve, marks slot two in ballot one and loses power.
Prepare ballot two. The vote now carries ballot two. The marker inside
still carries ballot one. Try using that slot for a new read.
-/

namespace HistoryTests.ReadMarker
open QuorumKit.Paxos QuorumKit.Paxos.History

private abbrev Value := Entry String
private abbrev Cluster := State Value
private def group := Configuration.majority [0]
private def start : Cluster := {}
private def rows : Replies Value := [(0, {})]

private def openBallot (state : Cluster) (b : Ballot) : Cluster :=
  let disk := (state.logs 0).disk
  state.promise group 0 b ((disk.prepare b).getD disk)

private def save (state : Cluster) (s : Slot) (v : Vote Value) : Cluster :=
  let disk := (state.logs 0).disk
  state.vote 0 s v ((disk.accept s v).getD disk)

private def leader := (openBallot start 1).enter 0 (.leading 1 rows)
private def correction : Vote Value := ⟨1, .command "Steve"⟩
private def corrected := save leader 1 correction
private def ticket : Vote Value := ⟨1, .barrier 1⟩
private def marked := save corrected 2 ticket

private theorem ready : Tagged group corrected := by
  have init : Tagged group start := .start (by decide)
  have opened : Tagged group (openBallot start 1) := init.promise 0 1 _ (by decide) (.inl rfl) rfl
  have active : Tagged group leader := by
    refine .keep opened (.freeze 1 rows rfl (by decide) rfl (by decide) ?_) (fun _ => rfl)
    intro row member
    simp [rows] at member
    subst row
    exact List.mem_cons_self
  exact .issue active 1 correction _ rows (.command "Steve") (by decide) rfl rfl rfl rfl

private theorem stamped : Tagged group marked :=
  .issue ready 2 ticket _ rows (.barrier 1) (by decide) rfl rfl rfl rfl

private theorem receipt : Delivery group corrected [(1, correction)] [correction.value] := by
  refine .print (.hear .empty [(0, correction)] ?_ rfl) List.mem_cons_self
  intro r member
  simp at member
  subst r
  exact List.mem_cons_self

private theorem read : Delivery group marked [(2, ticket), (1, correction)] [correction.value, ticket.value] := by
  have sent : Step group corrected marked :=
    .issue 2 ticket _ rows (.barrier 1) (by decide) rfl rfl rfl
  refine .print (.hear (receipt.keep sent) [(0, ticket)] ?_ rfl) List.mem_cons_self
  intro r member
  simp at member
  subst r
  exact List.mem_cons_self

example : [correction.value] <+: [correction.value, ticket.value].take 1 := by
  have sent : Step group corrected marked :=
    .issue 2 ticket _ rows (.barrier 1) (by decide) rfl rfl rfl
  exact ready.read_after (b := 1) rfl receipt (.step .same sent) read rfl

private def restart := marked.enter 0 .idle
private def table : Replies Value := [(0, (restart.logs 0).disk)]
private def back := (openBallot restart 2).enter 0 (.leading 2 table)
private def recovered : Vote Value := ⟨2, .barrier 1⟩
private def done := save back 2 recovered

private theorem recoveredRun : Tagged group done := by
  have stopped : Tagged group restart := .keep stamped (.restart 0) (fun _ => rfl)
  have opened : Tagged group (openBallot restart 2) := stopped.promise 0 2 _ (by decide) (.inl rfl) rfl
  have active : Tagged group back := by
    refine .keep opened (.freeze 2 table rfl (by decide) rfl (by decide) ?_) (fun _ => rfl)
    intro row member
    simp [table] at member
    subst row
    exact List.mem_cons_self
  exact .issue active 2 recovered _ table .hole (by decide) rfl rfl rfl rfl

example : done.Issued group 2 ticket :=
  recoveredRun.origin (p := 0) (v := recovered) List.mem_cons_self rfl

example : (done.logs 0).disk.accepted 2 ≠ none := by decide
example : Entry.fresh 2 ticket.value = false := rfl
example : Entry.matchesRead 2 1 2 recovered.value = true := rfl
example : Entry.matchesRead 2 2 2 recovered.value = false := rfl
example : Entry.matchesRead 3 1 2 recovered.value = false := rfl
example : Entry.matchesRead 2 1 2 (.hole : Value) = false := rfl
example : Entry.matchesRead 2 1 2 (.command "") = false := rfl

example : [correction.value, recovered.value].foldl (Entry.apply fun _ name => name) "Gale" = "Steve" := rfl

end HistoryTests.ReadMarker
