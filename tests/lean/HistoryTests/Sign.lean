import QuorumKit.ABD.History

/-!
# Does the proof cover an interrupted write?

Alice reserves one and sends Steve to A. Bob sees it and helps the write
reach B. He gets his answer at event six. Alice never returns. Build the
a run from these events and ask for a sequential account.
-/

namespace HistoryTests.Sign
open QuorumKit.ABD QuorumKit.ABD.History
open QuorumKit.Specification.AtomicRegister

private def alice : Call String := ⟨0, 0, .write "Steve" none⟩
private def bob : Call String := ⟨1, 3, .read (some (6, "Steve"))⟩
private def steve : Cell String := ⟨⟨1, 0⟩, "Steve"⟩
private def gale := Cell.initial "Gale"
private def id := reserve 1 0

private def trace : Trace String where
  initial := "Gale"
  group := Group.majority [0, 1, 2]
  writers := .single 0
  calls := [alice, bob]
  tag := fun _ => steve.tag
  disk := fun t p => if (p = 0 ∧ 2 ≤ t) ∨ (p = 1 ∧ 5 ≤ t) then steve else gale
  reserved := fun t p => if t = 0 ∨ p ≠ 0 then 0 else 1
  owner := fun t => if t = 0 then some alice else none

private theorem issued : trace.Issued alice 0 :=
  ⟨by decide, by decide, rfl, ⟨"Steve", none, rfl⟩, by decide,
    ⟨Tag.initial, ⟨rfl, rfl⟩, rfl⟩, rfl⟩

private theorem durable : trace.Durable where
  boot := by intro p; simp [trace, gale]
  reserve := by intro i p; simp [trace]; split <;> split <;> omega
  step := by
    intro t p
    by_cases first : t = 1 ∧ p = 0
    · obtain ⟨rfl, rfl⟩ := first
      exact Or.inr ⟨steve, Or.inl ⟨alice, 0, by decide, issued, ⟨none, rfl⟩, rfl⟩, rfl⟩

    by_cases copy : t = 4 ∧ p = 1
    · obtain ⟨rfl, rfl⟩ := copy
      exact Or.inr ⟨steve, Or.inr ⟨3, 0, by decide, rfl⟩, rfl⟩

    left
    simp only [trace]
    split <;> split <;> first | rfl | omega

private theorem execution : trace.Execution where
  toDurable := durable
  wellFormed := by
    constructor
    · decide
    · simp [trace, alice, bob, Call.finish]
    · simp [trace, alice, bob]
  writes := by simp [trace, alice, bob]
  reads := by
    intro r h t v answer
    simp [trace] at h
    rcases h with rfl | rfl
    · contradiction
    obtain ⟨rfl, rfl⟩ : 6 = t ∧ "Steve" = v := by simpa [bob] using answer
    let a : Report String := ⟨id, 0, steve⟩
    let b : Report String := ⟨id, 1, gale⟩
    refine ⟨id, [a, b], a, rfl, rfl, ?_⟩
    intro r member
    simp at member
    rcases member with rfl | rfl <;> exact ⟨3, by decide, by decide, rfl⟩
  saved := by
    intro op h t finish
    simp [trace] at h
    rcases h with rfl | rfl
    · contradiction
    have : t = 6 := by simpa [bob, Call.finish] using finish.symm
    subst t
    let ack := fun p => Ack.mk id p steve.tag steve.tag
    refine ⟨id, [ack 0, ack 1], rfl, ?_⟩
    intro a member
    simp at member
    rcases member with rfl | rfl <;> exact ⟨5, by decide, by decide, rfl⟩

example : Linearizable "Gale" [alice, bob] := Trace.linearizable execution

end HistoryTests.Sign
