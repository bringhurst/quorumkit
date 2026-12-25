import QuorumKit.ABD.History

/-!
# Both writers see Moon. Who wins?

Ada and Bo query before either sends a copy. They reserve the same
counter. Bo gets his receipt first. Charlie reads after both finish.
Try using only the counter to tell the two writes apart.
-/

namespace HistoryTests.Writers
open QuorumKit.ABD QuorumKit.ABD.History
open QuorumKit.Specification.AtomicRegister

private def group := Group.majority [0, 1, 2]
private def moon := Cell.initial "Moon"
private def steve : Cell String := ⟨⟨1, 0⟩, "Steve"⟩
private def shirley : Cell String := ⟨⟨1, 1⟩, "Shirley"⟩
private def query (p : Nat) : List (Report String) :=
  [⟨reserve p 0, 0, moon⟩, ⟨reserve p 0, 1, moon⟩]

#guard multiWrite group (reserve 0 0) 0 "Steve" (query 0) == some steve
#guard multiWrite group (reserve 1 0) 0 "Shirley" (query 1) == some shirley
#guard multiWrite group (reserve 1 0) 7 "Shirley" (query 1) == some ⟨⟨8, 1⟩, "Shirley"⟩
#guard multiWrite group (reserve 1 0) 0 "Shirley" (query 0) == none
#guard multiWrite group (reserve 3 0) 0 "Shirley" (query 3) == none

private def ada : Call String := ⟨0, 0, .write "Steve" (some 7)⟩
private def bo : Call String := ⟨1, 1, .write "Shirley" (some 6)⟩
private def charlie : Call String := ⟨2, 8, .read (some (9, "Shirley"))⟩

private def shop : Trace String where
  initial := "Moon"
  group := group
  writers := .multi
  calls := [ada, bo, charlie]
  tag := fun op => if op.start = 0 then steve.tag else shirley.tag
  disk := fun t p => if t ≥ 5 ∧ (p = 1 ∨ p = 2) then shirley
    else if t ≥ 4 ∧ p = 0 then steve else moon
  reserved := fun t p => if (p = 0 ∧ t ≥ 3) ∨ (p = 1 ∧ t ≥ 4) then 1 else 0
  owner := fun t => if t = 2 then some ada else if t = 3 then some bo else none

private theorem first : shop.Issued ada 2 := by
  refine shop.issue_multi (id := reserve 0 0) (answers := query 0) (value := "Steve")
    rfl (by decide) (by decide) rfl ⟨_, rfl⟩ ?_ rfl rfl
  intro r h
  simp [query] at h
  rcases h with rfl | rfl <;> exact ⟨2, by decide, by decide, rfl⟩

private theorem second : shop.Issued bo 3 := by
  refine shop.issue_multi (id := reserve 1 0) (answers := query 1) (value := "Shirley")
    rfl (by decide) (by decide) rfl ⟨_, rfl⟩ ?_ rfl rfl
  intro r h
  simp [query] at h
  rcases h with rfl | rfl <;> exact ⟨2, by decide, by decide, rfl⟩

private theorem durable : shop.Durable where
  boot := by intro p; simp [shop, moon]
  reserve := by intro i p; simp [shop]; split <;> split <;> omega
  step := by
    intro t p
    by_cases a : t = 3 ∧ p = 0
    · obtain ⟨rfl, rfl⟩ := a
      exact Or.inr ⟨steve, Or.inl ⟨ada, 2, by decide, first, ⟨_, rfl⟩, rfl⟩, rfl⟩

    by_cases b : t = 4 ∧ (p = 1 ∨ p = 2)
    · rcases b with ⟨rfl, rfl | rfl⟩ <;>
        exact Or.inr ⟨shirley, Or.inl ⟨bo, 3, by decide, second, ⟨_, rfl⟩, rfl⟩, rfl⟩

    left
    simp only [shop]
    repeat' split
    all_goals first | rfl | omega

private theorem execution : shop.Execution where
  toDurable := durable
  wellFormed := by
    constructor
    · decide
    · simp [shop, ada, bo, charlie, Call.finish]
    · simp [shop, ada, bo, charlie]
  writes := by
    intro w h value t done
    simp [shop] at h
    rcases h with rfl | rfl | rfl
    · have : 7 = t := by simp [ada] at done; exact done.2
      exact ⟨2, by omega, first⟩
    · have : 6 = t := by simp [bo] at done; exact done.2
      exact ⟨3, by omega, second⟩
    · contradiction
  reads := by
    intro r h t v answer
    simp [shop] at h
    rcases h with rfl | rfl | rfl <;> try contradiction
    obtain ⟨rfl, rfl⟩ : 9 = t ∧ "Shirley" = v := by simpa [charlie] using answer
    let a : Report String := ⟨reserve 2 0, 0, steve⟩
    let c : Report String := ⟨reserve 2 0, 2, shirley⟩
    refine ⟨reserve 2 0, [a, c], c, rfl, rfl, ?_⟩
    intro r member
    simp at member
    rcases member with rfl | rfl <;> exact ⟨8, by decide, by decide, rfl⟩
  saved := by
    intro op h t done
    simp [shop] at h
    rcases h with rfl | rfl | rfl
    · -- C can acknowledge Ada's request with Bo's higher tag on disk.
      have : 7 = t := by simpa [ada, Call.finish] using done
      subst t
      let id := reserve 0 0
      let a := Ack.mk id 0 steve.tag steve.tag
      let c := Ack.mk id 2 steve.tag shirley.tag
      refine ⟨id, [a, c], rfl, ?_⟩
      intro ack member
      simp at member
      rcases member with rfl | rfl <;> exact ⟨5, by decide, by decide, rfl⟩
    · have : 6 = t := by simpa [bo, Call.finish] using done
      subst t
      let ack := fun p => Ack.mk (reserve 1 0) p shirley.tag shirley.tag
      refine ⟨reserve 1 0, [ack 1, ack 2], rfl, ?_⟩
      intro a member
      simp at member
      rcases member with rfl | rfl <;> exact ⟨5, by decide, by decide, rfl⟩
    · have : 9 = t := by simpa [charlie, Call.finish] using done
      subst t
      let ack := fun p => Ack.mk (reserve 2 0) p shirley.tag shirley.tag
      refine ⟨reserve 2 0, [ack 1, ack 2], rfl, ?_⟩
      intro a member
      simp at member
      rcases member with rfl | rfl <;> exact ⟨9, by decide, by decide, rfl⟩

example : Linearizable "Moon" [ada, bo, charlie] := Trace.linearizable execution

end HistoryTests.Writers
