import QuorumKit.BPCon.History.PCon

/-!
# How far can a permission travel?

Clear both names before anyone votes. Give Steve the only instruction
and let A and B vote. Skip the next instruction. Does ballot three have
to hear about ballot one directly? Try citing ballot two instead.
-/

namespace HistoryTests.PCon
open QuorumKit.BPCon.History.PCon
open Message

private def registry : Group where
  quorum peers := peers = [0, 1] ∨ peers = [1, 2] ∨ peers = [0, 2]
  meet := by
    intro a b first second
    rcases first with rfl | rfl | rfl <;> rcases second with rfl | rfl | rfl <;> simp

private def applicant (name : String) := name = "Steve" ∨ name = "Shirley"

private def cleared : Sends String :=
  [permit 1 "Shirley", permit 1 "Steve", promise 1 1, promise 0 1, ask 1]

private theorem both : Run registry applicant cleared := by
  have initial : Run registry applicant [] := .start
  have request := initial.send (.ask 1)
  have a := request.send (.promise 0 1 (by decide) (by simp) (by simp))
  have b := a.send (.promise 1 1 (by decide) (by simp) (by simp))
  have alice := b.send (.permit 1 "Steve" (.inl rfl) [0, 1] (.inl rfl) (by simp) (.empty (by simp)))
  exact alice.send (.permit 1 "Shirley" (.inr rfl) [0, 1] (.inl rfl) (by simp) (.empty (by simp)))

private def decided := vote 1 1 "Steve" :: vote 0 1 "Steve" :: issue 1 "Steve" :: cleared

private theorem first : Run registry applicant decided := by
  have instruction := both.send (.issue 1 "Steve" (by decide) (by simp [cleared]))
  have a := instruction.send (.vote 0 1 "Steve" (by decide) (by simp [cleared]) (by simp [cleared]))
  exact a.send (.vote 1 1 "Steve" (by decide) (by simp [cleared]) (by simp [cleared]))

example : ¬ Enabled registry applicant decided (.issue 1 "Shirley") := by
  intro next
  cases next with
  | issue _ _ _ unused => exact unused "Steve" (by decide)

-- B reports Steve. C has no vote. Shirley's real permission from
-- ballot one cannot explain B's answer.
private def reports := promise 2 2 :: promise 1 2 :: ask 2 :: decided

private theorem promised : Run registry applicant reports := by
  have b := (first.send (.ask 2)).send (.promise 1 2 (by decide)
    (by simp [decided, cleared]) (by simp [decided, cleared]))
  exact b.send (.promise 2 2 (by decide) (by simp [decided, cleared]) (by simp [decided, cleared]))

-- C has just heard the old instruction for Steve. It is too late.
example : ¬ Enabled registry applicant reports (.vote 2 1 "Steve") := by
  intro next
  cases next with
  | vote _ _ _ _ openBallot _ => exact absurd (openBallot 2 (by decide)) (by decide)

example : ¬ Reason reports [1, 2] 2 "Shirley" := by
  intro reason
  cases reason with
  | empty none => exact none 1 (by decide) 1 (by decide) "Steve" (by decide)
  | earlier c lower _ limit =>
    have one := limit 1 (by decide) 1 (by decide) "Steve" (by decide)
    rcases one with later | ⟨_, same⟩
    · exact Nat.lt_irrefl 1 (Nat.lt_of_lt_of_le later (Nat.le_of_lt_succ lower))
    · contradiction

private def silent := permit 2 "Steve" :: reports
private def again := permit 3 "Steve" :: promise 2 3 :: promise 0 3 :: ask 3 :: silent

private theorem third : Run registry applicant again := by
  have two : Run registry applicant silent := promised.send (.permit 2 "Steve" (.inl rfl)
    [1, 2] (.inr (.inl rfl)) (by simp [reports])
    (.earlier 1 (by decide) (by decide) (by
      simp [reports, decided, cleared]
      intro d _ same
      exact .inr same)))

  have a := (two.send (.ask 3)).send (.promise 0 3 (by decide)
    (by simp [silent, reports, decided, cleared]) (by simp [silent, reports, decided, cleared]))
  have c := a.send (.promise 2 3 (by decide)
    (by simp [silent, reports, decided, cleared]) (by simp [silent, reports, decided, cleared]))

  exact c.send (.permit 3 "Steve" (.inl rfl) [0, 2] (.inr (.inr rfl)) (by simp)
    (.earlier 2 (by decide) (by decide) (by
      simp [silent, reports, decided, cleared]
      intro d _ same
      subst d
      exact .inl (by decide))))

private def done := vote 2 3 "Steve" :: vote 0 3 "Steve" :: issue 3 "Steve" :: again

private theorem decision : Run registry applicant done := by
  have instruction := third.send (.issue 3 "Steve" (by decide)
    (by simp [again, silent, reports, decided, cleared]))
  have a := instruction.send (.vote 0 3 "Steve" (by decide)
    (by simp [again, silent, reports, decided, cleared]) (by simp [again, silent, reports, decided, cleared]))
  exact a.send (.vote 2 3 "Steve" (by decide)
    (by simp [again, silent, reports, decided, cleared]) (by simp [again, silent, reports, decided, cleared]))

private theorem morning : Chosen registry done 1 "Steve" := by
  have won : Chosen registry decided 1 "Steve" := ⟨[0, 1], .inl rfl, by simp [decided]⟩
  apply won.keep
  intro message member
  simp [done, again, silent, reports, member]

private theorem evening : Chosen registry done 3 "Steve" :=
  ⟨[0, 2], .inr (.inr rfl), by simp [done]⟩

example {name : String} (later : Chosen registry done 3 name) : name = "Steve" :=
  decision.agreement later morning

example : applicant "Steve" := decision.validity evening

end HistoryTests.PCon
