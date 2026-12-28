import QuorumKit.Placement.Selection

/-!
# Can a high score put two copies on A?

Give both disks on A the top scores. A legal triple still needs two
other hosts. Follow the winning list back through the sort and the
filter to the original inventory. No assumption on the scores enters
the proof.
-/

namespace QuorumKit.Placement.History

variable {stores selected : List Store} {policy : Policy} {score : Store → Nat}

private theorem from_pool {count : Nat} (picked : selected ∈ choices count stores) :
    ∀ store ∈ selected, store ∈ stores := by
  induction stores generalizing count selected with
  | nil => cases count <;> simp [choices] at picked <;> simp [picked]
  | cons first rest fromRest =>
    cases count with
    | zero =>
      simp [choices] at picked
      simp [picked]
    | succ count =>
      simp only [choices, List.mem_append, List.mem_map] at picked
      rcases picked with ⟨others, member, rfl⟩ | skipped
      · intro store present
        rcases List.mem_cons.mp present with rfl | found
        · exact List.mem_cons_self
        · exact List.mem_cons_of_mem _ (fromRest member store found)
      · exact fun store member => List.mem_cons_of_mem _ (fromRest skipped store member)

theorem selected_from (chosen : select policy stores score = .ok selected) :
    policy.legal selected ∧ ∀ store ∈ selected, store ∈ stores := by
  simp only [select] at chosen
  repeat' first | contradiction | split at chosen
  rename_i found
  cases chosen

  refine ⟨List.find?_some found, ?_⟩
  intro store member
  have ordered := from_pool (List.mem_of_find?_eq_some found) store member
  exact (List.mem_filter.mp (List.mem_mergeSort.mp ordered)).1

theorem different_hosts (chosen : select policy stores score = .ok selected) :
    (selected.map (·.host.id)).Nodup := by
  have legal := (selected_from chosen).1
  simp [Policy.legal] at legal
  exact legal.1.1.2

end QuorumKit.Placement.History
