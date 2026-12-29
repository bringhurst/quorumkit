import QuorumKit.Paxos.History.Fast.Native
import QuorumKit.Paxos.History.Fast.Reachable

/-!
# Nobody brought Alice a receipt

A opens a fast round and crashes. Its invitation still reaches all
five voters. B hears Shirley first. ACDE save Steve. Lose every reply
and let A ask only ABC about the caption. Can Bob win the next round?
-/

namespace HistoryTests.FastDrawing

open QuorumKit.Paxos QuorumKit.Paxos.Fast QuorumKit.Paxos.History
open QuorumKit.Paxos.History.Fast

private def rules : Quorums := ⟨Configuration.majority [0, 1, 2, 3, 4], 4⟩
private def proposedName (name : String) := name = "Steve" ∨ name = "Shirley"
private def start : World String := {}
private def steve : Vote String := ⟨1, "Steve"⟩
private def shirley : Vote String := ⟨1, "Shirley"⟩

private def prepare (world : World String) (b : Ballot) (p : Peer) :=
  let disk := (world.logs p).disk
  world.promise rules p b ((rules.prepare p 0 b disk).getD disk)

private def save (world : World String) (p : Peer) (m : Permission String) (v : Vote String) :=
  let disk := (world.logs p).disk
  world.vote p v ((rules.cast p 0 disk m v).getD disk)

private def a := prepare start 1 0
private def b := prepare a 1 1
private def c := prepare b 1 2
private def empty : List (Promise String) := [⟨0, 1, none⟩, ⟨1, 1, none⟩, ⟨2, 1, none⟩]
private def opened := (c.send 0 1 .free).wait 0 none

example : rules.owner 1 = 0 ∧ rules.owner 2 = 0 ∧ rules.owner 3 = 1 := by decide
example : rules.owner 11 = 0 := by decide
example : rules.invite 1 1 empty none = none := rfl
example : rules.prepare 0 1 1 (start.logs 0).disk = none := rfl
example : rules.prepare 5 0 1 (start.logs 0).disk = none := rfl
example : rules.prepare 0 0 1 (opened.logs 0).disk = none := rfl
example : opened.pending 0 = none := rfl

private theorem fast : Run rules proposedName opened := by
  have initial : Run rules proposedName start := .start rfl
  have one : Run rules proposedName a := .prepare initial 0 1 _ (.inl rfl) rfl
  have two : Run rules proposedName b := .prepare one 1 1 _ (.inr ⟨{}, List.mem_cons_self⟩) rfl
  have three : Run rules proposedName c := .prepare two 2 1 _ (.inr ⟨{}, List.mem_cons_self⟩) rfl
  refine .restart (.invite three 1 empty none .free rfl ?_ (by simp) rfl) 0
  intro r present
  simp [empty] at present
  rcases present with rfl | rfl | rfl <;> exact ⟨{}, List.mem_cons_self, rfl⟩

private def first := save opened 0 .free steve
private def split := (save first 1 .free shirley).wait 1 none
private def third := save split 2 .free steve
private def fourth := save third 3 .free steve
private def afterFast := save fourth 4 .free steve

-- B cannot change its vote after a restart. D and E can vote without
-- answering prepare. They still need the owner's invitation.
example : rules.cast 1 0 (split.logs 1).disk .free steve = none := rfl
example : (rules.cast 1 0 (split.logs 1).disk .free shirley).isSome = true := rfl
example : rules.cast 3 1 (split.logs 3).disk .free steve = none := rfl
example : rules.cast 3 0 (split.logs 3).disk (.only "Shirley") steve = none := rfl

private theorem fastVotes : Run rules proposedName afterFast := by
  have one : Run rules proposedName first :=
    .vote fast 0 steve .free _ List.mem_cons_self (fun _ => .inl rfl) rfl
  have two : Run rules proposedName split :=
    .restart (.vote one 1 shirley .free _ List.mem_cons_self (fun _ => .inr rfl) rfl) 1
  have three : Run rules proposedName third :=
    .vote two 2 steve .free _ List.mem_cons_self (fun _ => .inl rfl) rfl
  have four : Run rules proposedName fourth :=
    .vote three 3 steve .free _ List.mem_cons_self (fun _ => .inl rfl) rfl
  exact .vote four 4 steve .free _ List.mem_cons_self (fun _ => .inl rfl) rfl

private def askA := prepare afterFast 2 0
private def askB := prepare askA 2 1
private def askC := prepare askB 2 2
private def replies : List (Promise String) :=
  [⟨1, 2, some shirley⟩, ⟨0, 2, some steve⟩, ⟨2, 2, some steve⟩]
private def fixed := askC.send 0 2 (.only "Steve")
private def recovered : Vote String := ⟨2, "Steve"⟩

-- A, B and C fill the prepare table. A fast win needs four votes.
example : rules.prepared 2 replies = true :=
  History.Fast.prepared (size := 5) (prepares := 3) (classic := 3) (fast := 4) rfl rfl rfl

private theorem classic : Run rules proposedName fixed := by
  have one : Run rules proposedName askA := .prepare fastVotes 0 2 _ (.inl rfl) rfl
  have two : Run rules proposedName askB :=
    .prepare one 1 2 _ (.inr ⟨(afterFast.logs 0).disk, List.mem_cons_self⟩) rfl
  have three : Run rules proposedName askC :=
    .prepare two 2 2 _ (.inr ⟨(afterFast.logs 0).disk, List.mem_cons_self⟩) rfl
  refine .invite three 2 replies (some "Shirley") (.only "Steve") rfl ?_ ?_ rfl
  · intro r present
    simp [replies] at present
    rcases present with rfl | rfl | rfl
    · exact ⟨(afterFast.logs 1).disk, List.mem_cons_self, rfl⟩
    · exact ⟨(afterFast.logs 0).disk, List.mem_cons_self, rfl⟩
    · exact ⟨(afterFast.logs 2).disk, List.mem_cons_self, rfl⟩
  · intro name choice
    cases choice
    exact .inr rfl

example : rules.cast 2 0 (fixed.logs 2).disk .free recovered = none := rfl
example : rules.cast 2 0 (fixed.logs 2).disk .free steve = none := rfl
example : rules.invite 0 2 (empty.map fun r => { r with ballot := 2 }) none = none := rfl

private def x := save fixed 0 (.only "Steve") recovered
private def y := save x 1 (.only "Steve") recovered
private def done := save y 2 (.only "Steve") recovered

private theorem second : Run rules proposedName done := by
  have one : Run rules proposedName x :=
    .vote classic 0 recovered (.only "Steve") _ List.mem_cons_self (by simp) rfl
  have two : Run rules proposedName y :=
    .vote one 1 recovered (.only "Steve") _ List.mem_cons_self (by simp) rfl
  exact .vote two 2 recovered (.only "Steve") _ List.mem_cons_self (by simp) rfl

-- A and C have replaced their votes. The history still has both choices.
private theorem earlier : second.drawing.Chosen steve := by
  let answers : List (Peer × Vote String) :=
    [(0, steve), (1, shirley), (2, steve), (3, steve), (4, steve)]
  have same := History.Fast.learned_mask (size := 5) (prepares := 3) (classic := 3) (fast := 4)
    (proposal := steve) (answers := answers) (by decide) (by decide)

  have mask : replyMask (supporters steve answers) = 29 := by decide
  rw [mask] at same
  refine second.drawing.learned_chosen (votes := answers) ?_ (same.symm.trans (by decide))
  intro r present
  simp [answers] at present
  rcases present with rfl | rfl | rfl | rfl | rfl <;> decide

private theorem later : second.drawing.Chosen recovered := by
  refine ⟨[0, 1, 2], by decide, ?_⟩
  intro p present
  simp at present
  rcases present with rfl | rfl | rfl <;> exact List.mem_cons_self

example : steve.value = recovered.value := second.drawing.agreement earlier later
example : proposedName recovered.value := second.validity later

end HistoryTests.FastDrawing
