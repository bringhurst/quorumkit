import QuorumKit.Paxos.History.Families

/-!
# Who carries Ada from BE to CF?

A uses ABC to prepare. BE chooses Ada. The power fails upstairs.
E gets promises from DEF and draws Bo. Predict the name C will save
when it comes back with no news of the first result.
-/

namespace HistoryTests.Columns

open QuorumKit.Paxos QuorumKit.Paxos.History.Family

private def grid : Families := ⟨6, [7, 56], [9, 18, 36]⟩
private def owner (b : Ballot) : Peer := (b - 1) % 6
private abbrev Shop := Disks String
private def start : Shop := fun _ => {}

private def promise (shop : Shop) (peer : Peer) (b : Ballot) : Shop :=
  let old := shop peer
  let disk := (old.disk.prepare b).getD old.disk
  save shop peer { old with disk, promises := (b, old.disk) :: old.promises }

private def vote (shop : Shop) (peer : Peer) (p : Vote String) : Shop :=
  let old := shop peer
  let disk := (old.disk.accept 1 p).getD old.disk
  save shop peer { old with disk, votes := (1, p) :: old.votes }

private def ada : Vote String := ⟨1, "Ada"⟩
private def a := promise start 0 1
private def ab := promise a 1 1
private def abc := promise ab 2 1
private def sent := vote abc 0 ada
private def b := vote sent 1 ada
private def be := vote b 4 ada

private theorem first : Run grid owner be := by
  have init : Run grid owner start := .start (by decide)
  have one : Run grid owner a := .promise init 0 1 _ (by decide) rfl
  have two : Run grid owner ab := .promise one 1 1 _ (by decide) rfl
  have three : Run grid owner abc := .promise two 2 1 _ (by decide) rfl
  have selected : Selected grid abc 1 ada := by
    refine ⟨[⟨0, 1, none⟩, ⟨1, 1, none⟩, ⟨2, 1, none⟩], "Ada", ?_, rfl⟩
    intro r member
    simp at member
    rcases member with rfl | rfl | rfl <;> exact ⟨{}, List.mem_cons_self, rfl⟩

  have issued : Run grid owner sent := .vote three 0 1 ada _ (by decide) (.inr ⟨rfl, selected⟩) rfl
  have left : Run grid owner b := .vote issued 1 1 ada _ (by decide) (.inl List.mem_cons_self) rfl
  exact .vote left 4 1 ada _ (by decide) (.inl List.mem_cons_self) rfl

private def e := promise be 4 5
private def de := promise e 3 5
private def downstairs := promise de 5 5
private def recovered : Vote String := ⟨5, "Ada"⟩
private def adopted := vote downstairs 4 recovered
private def f := vote adopted 5 recovered
private def cf := vote f 2 recovered

private theorem takeover : Run grid owner cf := by
  have one : Run grid owner e := .promise first 4 5 _ (by decide) rfl
  have two : Run grid owner de := .promise one 3 5 _ (by decide) rfl
  have three : Run grid owner downstairs := .promise two 5 5 _ (by decide) rfl
  have selected : Selected grid downstairs 1 recovered := by
    refine ⟨[⟨3, 5, none⟩, ⟨4, 5, some ada⟩, ⟨5, 5, none⟩], "Bo", ?_, rfl⟩
    intro r member
    simp at member
    rcases member with rfl | rfl | rfl
    · exact ⟨{}, List.mem_cons_self, rfl⟩
    · exact ⟨(be 4).disk, List.mem_cons_self, rfl⟩
    · exact ⟨{}, List.mem_cons_self, rfl⟩

  have issued : Run grid owner adopted :=
    .vote three 4 1 recovered _ (by decide) (.inr ⟨rfl, selected⟩) rfl
  have right : Run grid owner f :=
    .vote issued 5 1 recovered _ (by decide) (.inl List.mem_cons_self) rfl
  exact .vote right 2 1 recovered _ (by decide) (.inl List.mem_cons_self) rfl

-- E has overwritten its old vote. Both receipts still have witnesses.
example : ada.value = recovered.value := by
  have earlier : Chosen grid cf 1 ada := by
    refine learned_chosen (replies := [(1, ada), (4, ada)]) ?_ (by decide)
    intro r member
    simp at member
    rcases member with rfl | rfl <;> decide
  have later : Chosen grid cf 1 recovered := by
    refine learned_chosen (replies := [(2, recovered), (5, recovered)]) ?_ (by decide)
    intro r member
    simp at member
    rcases member with rfl | rfl <;> decide
  exact takeover.agreement earlier later

end HistoryTests.Columns
