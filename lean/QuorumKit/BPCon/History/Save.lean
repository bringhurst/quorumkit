import QuorumKit.BPCon.History.Records

/-!
# What does a successful save establish?

A writes a new image and signs the matching bytes. Which event in the
proof records that exact promise, approval or vote? Follow each native
step into the notebook from *Byzantizing Paxos by Refinement*, §5.

The store provides the latest complete image to one writer. The host
checks the incoming signatures and the submitted proposal. A crash can lose
the reply after publication. It cannot undo the save.
-/

namespace QuorumKit.BPCon.History

open Native

variable {d : Drawing} {view : View d.roster} {input : ByteArray → Prop} {w : World ByteArray}
  {p : UInt8} {disk : Disk ByteArray} {round prior : UInt64} {name : ByteArray} {save : Save}

/-- The new bytes reopen at the right voter. Its reply has an entry in
this same execution, even if a crash prevents anyone from receiving it. -/
structure Published (view : View d.roster) (input : ByteArray → Prop) (p : UInt8)
    (before w : World ByteArray) (save : Save) : Prop where
  steps : Step view input before w ∨
    ∃ middle, Step view input before middle ∧ Step view input middle w
  valid : save.image.valid = true
  image : save.image = ⟨d, p, (w.books p.toNat).disk⟩
  signed : Signed d w save.text.data.toList

theorem Published.run {before : World ByteArray} (event : Published view input p before w save)
    (prior : Run view input before) : Run view input w := by
  rcases event.steps with step | ⟨_, first, second⟩
  · exact prior.step step
  · exact (prior.step first).step second

theorem Published.reopen {before : World ByteArray} (event : Published view input p before w save)
    (read : Image.read d p save.image.bytes = some disk) : (w.books p.toNat).disk = disk := by
  have same := (History.reopen event.valid read).2.2
  simpa [event.image] using same

private theorem publish {before : World ByteArray} {old : Disk ByteArray} {body : List UInt8}
    (steps : Step view input before w ∨ ∃ middle, Step view input before middle ∧ Step view input middle w)
    (staged : (Image.mk d p old).stage disk body = some save)
    (written : (w.books p.toNat).disk = disk) (signed : Signed d w (body ++ [p])) :
    Published view input p before w save := by
  simp [Image.stage, guard, Option.bind_eq_some_iff] at staged
  obtain ⟨valid, rfl⟩ := staged
  exact ⟨steps, valid, by simp [written], by simpa using signed⟩

variable (honest : view.faulty p.toNat = false) (latest : (w.books p.toNat).disk = disk)

include honest latest in
theorem promise_save (staged : (Image.mk d p disk).prepare round = some save) :
    ∃ next, Published view input p w next save := by
  simp [Image.prepare, guard, Option.bind_eq_some_iff] at staged
  obtain ⟨after, row, step, valid, output⟩ := staged
  let asked := { w with requests := round.toNat :: w.requests }
  have written : Step view input asked (asked.promise p.toNat after row) :=
    .promise p.toNat round.toNat after row honest List.mem_cons_self (by simpa [asked, latest] using step)
  refine ⟨_, publish (.inr ⟨_, .ask round.toNat, written⟩) output
    (by simp [World.promise, World.write]) ?_⟩

  have owner : row.peer = p.toNat := by
    simp [Disk.prepare] at step
    obtain ⟨_, _, rfl⟩ := step
    rfl
  have sent : Signed d (asked.promise p.toNat after row)
      ((Answer.mk d row).body ++ [UInt8.ofNat row.peer]) :=
    .report _ valid (by simp [owner, World.promise, World.write])
  simpa [owner] using sent

private theorem readPages {pages : List Native.Page} {rows : List (Report ByteArray)}
    (signed : ∀ page ∈ pages, view.faulty page.peer.toNat = false →
      Signed d w (page.payload.data.toList ++ [page.peer]))
    (parsed : pages.mapM (fun page => Answer.read d page.peer page.payload) = some rows) :
    ∀ row ∈ rows, ∃ payload, (Answer.mk d row).check payload = true ∧
      (view.faulty row.peer = false → Signed d w (payload.data.toList ++ [UInt8.ofNat row.peer])) := by
  induction pages generalizing rows with
  | nil =>
    simp at parsed
    subst rows
    simp
  | cons page pages ih =>
    simp [List.mapM_cons, Option.bind_eq_some_iff] at parsed
    obtain ⟨first, read, rest, tail, rfl⟩ := parsed
    intro row member
    rcases List.mem_cons.mp member with rfl | later
    · obtain ⟨owner, checked⟩ := readAnswer read
      exact ⟨_, checked, by simpa [owner] using signed page List.mem_cons_self⟩
    · exact ih (fun r h => signed r (List.mem_cons_of_mem _ h)) tail row later

include honest latest in
theorem approval_save {pages : List Native.Page} (applicant : input name)
    (signed : ∀ page ∈ pages, view.faulty page.peer.toNat = false →
      Signed d w (page.payload.data.toList ++ [page.peer]))
    (staged : (Image.mk d p disk).approve round name prior pages = some save) :
    ∃ next, Published view input p w next save := by
  simp [Image.approve, guard, Option.bind_eq_some_iff] at staged
  obtain ⟨⟨valid, _⟩, rows, parsed, after, step, output⟩ := staged
  let approval : Subject := ⟨d, .approval, round, name⟩
  let request : Permission ByteArray :=
    ⟨approval.choice, ⟨rows, if prior = 0 then none else some prior.toNat⟩⟩
  have checked : request.proof.check d.roster round.toNat name = true := by
    simp [Disk.approve] at step
    exact step.1.2.2.2
  have cleared := permit (r := request) applicant (readPages signed parsed) checked
  refine ⟨_, publish (.inr ⟨_, cleared, .approve p.toNat request after honest List.mem_cons_self ?_⟩)
    output (by simp [World.approve, World.write]) ?_⟩
  · simpa [latest] using step
  exact .statement approval p valid (by simp [World.approve, World.write, Book.sent, request, approval])

include honest latest in
theorem vote_save {payload signers : ByteArray}
    (signed : ∀ voter ∈ signers.data.toList, view.faulty voter.toNat = false →
      Signed d w (payload.data.toList ++ [voter]))
    (staged : (Image.mk d p disk).cast round name payload signers = some save) :
    ∃ next, Published view input p w next save := by
  simp [Image.cast, guard, Option.bind_eq_some_iff] at staged
  obtain ⟨checked, after, step, output⟩ := staged
  let approval : Subject := ⟨d, .approval, round, name⟩
  have fields := checked
  simp only [Subject.check, Bool.and_eq_true, decide_eq_true_eq] at fields
  obtain ⟨⟨⟨valid, same⟩, _⟩, _⟩ := fields
  have genuine := (signatures valid same signed).authentic checked
  refine ⟨_, publish (.inl (.vote p.toNat approval.choice (approval.statements signers) after
    honest genuine ?_)) output (by simp [World.vote, World.write]) ?_⟩
  · simpa [latest] using step
  exact .statement { approval with stage := .vote } p valid
    (by simp [World.vote, World.write, Book.sent, approval, Subject.choice])

end QuorumKit.BPCon.History
