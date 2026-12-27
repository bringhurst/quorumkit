import QuorumKit.Paxos.History.FamilyRecovery
import QuorumKit.Paxos.History.Mask

/-!
# Who carries Ada from BE to CF?

A uses ABC to prepare. BE chooses Ada. The power fails upstairs.
E gets promises from DEF and draws Bo. Predict the name C will save
when it comes back with no news of the first result.
-/

namespace HistoryTests.Columns

open QuorumKit.Paxos QuorumKit.Paxos.History.Family

private def grid : Families := ⟨6, [7, 56], [9, 18, 36]⟩
private def policy : Families.Checked := ⟨grid, by decide⟩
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

-- E can hear from F twice. It still needs D for the lower floor.
example : grid.covers grid.prepares [5, 5, 4] = false := by
  have same := History.family_prepared_mask (voters := [5, 5, 4]) policy (by decide)
  exact same.symm.trans rfl

-- E has overwritten its old vote. Both receipts still have witnesses.
example : ada.value = recovered.value := by
  have earlier : Chosen grid cf 1 ada := by
    let answers : List (Peer × Vote String) := [(1, ada), (4, ada)]
    have same := History.family_learned_mask (proposal := ada) (answers := answers)
      policy (by decide) (by decide)

    have mask : History.replyMask (supporters ada answers) = 18 := by decide
    rw [mask] at same
    refine learned_chosen (replies := answers) ?_ (same.symm.trans (by decide))
    intro r member
    simp [answers] at member
    rcases member with rfl | rfl <;> decide
  have later : Chosen grid cf 1 recovered := by
    refine learned_chosen (replies := [(2, recovered), (5, recovered)]) ?_ (by decide)
    intro r member
    simp at member
    rcases member with rfl | rfl <;> decide
  exact takeover.agreement earlier later

-- This time E saves the till before promising ballot five. What can
-- the next cashier learn from E's empty slot?
private def paid : Checkpoint String := ⟨1, "Ada"⟩
private def name (_ value : String) := value
private def disk (p : Peer) := History.trim ⟨0, "Moon"⟩ (be p).disk
private def closed := Mirrors.write disk 4 ((disk 4).install paid)

private theorem printed : Printed grid be name "Moon" paid := by
  refine ⟨["Ada"], rfl, ?_⟩
  intro i value found
  cases i with
  | zero =>
    simp at found
    subst value
    refine ⟨1, [1, 4], by decide, ?_⟩
    intro p present
    simp at present
    rcases present with rfl | rfl <;> exact List.mem_cons_self
  | succ i => simp at found

private theorem checkpoint : Mirrors grid owner name "Moon" closed be :=
  (Mirrors.start first name "Moon").install 4 printed

example : (closed 4).suffix.accepted 1 = none ∧ (closed 4).accept 1 ⟨5, "Bo"⟩ = none := by decide

private def ask (disks : Peer → Compact String String) (p : Peer) :=
  Mirrors.write disks p (((disks p).prepare 5).getD (disks p))

private def ready := ask (ask (ask closed 4) 3) 5
private def rows : History.Replies String := [(3, {}), (4, (be 4).disk), (5, {})]
private def cuts (p : Peer) := (closed p).checkpoint
private def bo : Vote String := ⟨5, "Bo"⟩

-- Only E reports a cut. Slot two is the first place Bo can go.
example : ∃ full, Mirrors grid owner name "Moon"
    (Mirrors.write ready 4 (((ready 4).accept 2 bo).getD (ready 4)))
    (save downstairs 4 { downstairs 4 with disk := full, votes := (2, bo) :: (downstairs 4).votes }) := by
  have one : Mirrors grid owner name "Moon" (ask closed 4) e :=
    checkpoint.promise (b := 5) (by decide) rfl
  have two : Mirrors grid owner name "Moon" (ask (ask closed 4) 3) de :=
    one.promise (b := 5) (by decide) rfl
  have three : Mirrors grid owner name "Moon" ready downstairs :=
    two.promise (b := 5) (by decide) rfl

  refine three.issue (rows := rows) (copies := cuts) (fresh := "Bo") (by decide) rfl ?_ (by decide) rfl rfl
  intro row present
  simp [rows] at present
  rcases present with rfl | rfl | rfl <;> exact List.mem_cons_self

end HistoryTests.Columns
