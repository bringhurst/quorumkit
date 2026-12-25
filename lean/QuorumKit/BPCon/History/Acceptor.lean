import QuorumKit.BPCon.Acceptor
import QuorumKit.BPCon.History.Quorum

/-!
# Can B hide a vote by delaying a report?

B votes in ballot one, answers a prepare for three and votes again
in four. Deliver the answer last. Which votes must that page cover?
Every vote below three was already on the books when B answered.

Keep the whole notebook for the proof. The voter reads only `disk`.
See Lamport, *Byzantizing Paxos by Refinement*, §§5–6.
-/

namespace QuorumKit.BPCon.History

structure Book (α : Type) where
  disk : Disk α := {}
  reports : List (Report α) := []
  approvals : List (Choice α) := []
  votes : List (Choice α) := []

variable {α : Type} {group : Roster} {p : Peer} {book : Book α} {x y : Choice α}

/-- Save the new image before releasing a statement. A crash can lose
any number of deliveries. The next write starts from this disk. -/
inductive Recorded [DecidableEq α] (group : Roster) (p : Peer) : Book α → Prop where
  | empty : Recorded group p {}
  | prepare {before : Book α} {b disk row} (prior : Recorded group p before)
      (save : before.disk.prepare p b = some (disk, row)) :
      Recorded group p { before with disk, reports := row :: before.reports }
  | approve {before : Book α} {request disk} (prior : Recorded group p before)
      (save : before.disk.approve group request = some disk) :
      Recorded group p { before with disk, approvals := request.choice :: before.approvals }
  | cast {before : Book α} {v approvals disk} (prior : Recorded group p before)
      (save : before.disk.cast group v approvals = some disk) :
      Recorded group p { before with disk, votes := v :: before.votes }

/-- A newer vote can cover an older vote for any name. An approval
can replace only an approval of the same name. -/
private structure Latest (book : Book α) : Prop where
  votes : ∀ v ∈ book.votes, ∃ w, book.disk.vote = some w ∧
    (v.ballot < w.ballot ∨ v = w) ∧ w.ballot ≤ book.disk.floor
  origin : book.disk.approvals ⊆ book.approvals
  approvals : ∀ v ∈ book.approvals, ∃ w ∈ book.disk.approvals,
    w.name = v.name ∧ v.ballot ≤ w.ballot ∧ w.ballot ≤ book.disk.floor

namespace Recorded

variable [DecidableEq α] (run : Recorded group p book)

private theorem latest : Recorded group p book → Latest book := by
  intro saved
  induction saved with
  | empty => constructor <;> simp
  | prepare _ save ih =>
    simp [Disk.prepare] at save
    obtain ⟨higher, rfl, rfl⟩ := save
    refine ⟨?_, ih.origin, ?_⟩
    · intro v present
      obtain ⟨w, last, covers, floor⟩ := ih.votes v present
      exact ⟨w, last, covers, Nat.le_trans floor (Nat.le_of_lt higher)⟩
    · intro v present
      obtain ⟨w, last, same, covers, floor⟩ := ih.approvals v present
      exact ⟨w, last, same, covers, Nat.le_trans floor (Nat.le_of_lt higher)⟩
  | @approve before request disk _ save ih =>
    simp [Disk.approve] at save
    obtain ⟨⟨_, higher, _, _⟩, rfl⟩ := save
    refine ⟨?_, ?_, ?_⟩
    · intro v present
      obtain ⟨w, last, covers, floor⟩ := ih.votes v present
      exact ⟨w, last, covers, Nat.le_trans floor higher⟩
    · intro v kept
      rcases List.mem_cons.mp kept with rfl | old
      · exact List.mem_cons_self
      · exact List.mem_cons_of_mem _ (ih.origin (List.mem_filter.mp old).1)
    · intro v present
      rcases List.mem_cons.mp present with rfl | old
      · exact ⟨_, List.mem_cons_self, rfl, Nat.le_refl _, Nat.le_refl _⟩
      obtain ⟨w, last, same, covers, floor⟩ := ih.approvals v old
      by_cases replace : w.name = request.choice.name
      · exact ⟨_, List.mem_cons_self, replace.symm.trans same,
          Nat.le_trans covers (Nat.le_trans floor higher), Nat.le_refl _⟩
      · exact ⟨w, List.mem_cons_of_mem _ (List.mem_filter.mpr ⟨last, by simp [replace]⟩),
          same, covers, Nat.le_trans floor higher⟩
  | @cast before vote approvals disk _ save ih =>
    simp [Disk.cast] at save
    obtain ⟨⟨higher, fresh, _⟩, rfl⟩ := save
    refine ⟨?_, ih.origin, ?_⟩
    · intro v present
      refine ⟨vote, rfl, ?_, Nat.le_refl _⟩
      rcases List.mem_cons.mp present with rfl | old
      · exact .inr rfl
      obtain ⟨w, last, covers, _⟩ := ih.votes v old
      have newer := fresh w last
      exact .inl (covers.elim (fun lt => Nat.lt_trans lt newer) (fun same => same ▸ newer))
    · intro v present
      obtain ⟨w, last, same, covers, floor⟩ := ih.approvals v present
      exact ⟨w, last, same, covers, Nat.le_trans floor higher⟩

include run

theorem vote_floor (vote : x ∈ book.votes) : x.ballot ≤ book.disk.floor := by
  obtain ⟨_, _, earlier | rfl, floor⟩ := run.latest.votes x vote
  · exact Nat.le_trans (Nat.le_of_lt earlier) floor
  · exact floor

/-- Checking the last vote rules out every old vote in this ballot. -/
theorem vote_before {b : Ballot} (fresh : ∀ old ∈ book.disk.vote, old.ballot < b)
    (vote : x ∈ book.votes) : x.ballot < b := by
  obtain ⟨w, last, earlier | rfl, _⟩ := run.latest.votes x vote
  · exact Nat.lt_trans earlier (fresh w last)
  · exact fresh _ last

/-- The first approval of a name in a later ballot can erase an old
entry. Its ballot still rules out a second approval in the old ballot. -/
theorem one_approval (a : x ∈ book.approvals) (b : y ∈ book.approvals)
    (same : x.ballot = y.ballot) : x = y := by
  induction run with
  | empty => contradiction
  | prepare _ _ ih | cast _ _ ih => exact ih a b
  | @approve before request _ prior save ih =>
    simp [Disk.approve] at save
    have older : ∀ v ∈ before.approvals, v.ballot < request.choice.ballot := by
      intro v present
      obtain ⟨w, last, _, lower, _⟩ := prior.latest.approvals v present
      exact Nat.lt_of_le_of_lt lower (save.1.2.2.1 w last)
    rcases List.mem_cons.mp a with rfl | first <;> rcases List.mem_cons.mp b with rfl | second
    · rfl
    · exact False.elim ((Nat.ne_of_lt (older _ second)) same.symm)
    · exact False.elim ((Nat.ne_of_lt (older _ first)) same)
    · exact ih first second

end Recorded

/-- Read a delayed promise against the full history. The page still
accounts for every approval and vote below the promised ballot. -/
structure Page (p : Peer) (book : Book α) (row : Report α) : Prop where
  owner : row.peer = p
  floor : row.ballot ≤ book.disk.floor
  origin : row.approvals ⊆ book.approvals
  votes : ∀ v ∈ book.votes, v.ballot < row.ballot →
    ∃ w, row.vote = some w ∧ (v.ballot < w.ballot ∨ v = w)
  approvals : ∀ v ∈ book.approvals, v.ballot < row.ballot →
    ∃ w ∈ row.approvals, w.name = v.name ∧ v.ballot ≤ w.ballot

theorem Recorded.page [DecidableEq α] (run : Recorded group p book) {row : Report α}
    (sent : row ∈ book.reports) : Page p book row := by
  induction run with
  | empty => contradiction
  | prepare prior save ih =>
    simp [Disk.prepare] at save
    obtain ⟨higher, rfl, rfl⟩ := save
    rcases List.mem_cons.mp sent with rfl | old
    · refine ⟨rfl, Nat.le_refl _, prior.latest.origin, ?_, ?_⟩
      · intro v vote _
        obtain ⟨w, last, covers, _⟩ := prior.latest.votes v vote
        exact ⟨w, last, covers⟩
      · intro v approval _
        obtain ⟨w, last, same, covers, _⟩ := prior.latest.approvals v approval
        exact ⟨w, last, same, covers⟩
    · have page := ih old
      exact ⟨page.owner, Nat.le_trans page.floor (Nat.le_of_lt higher), page.origin,
        page.votes, page.approvals⟩
  | approve _ save ih =>
    simp [Disk.approve] at save
    obtain ⟨⟨_, higher, _, _⟩, rfl⟩ := save
    have page := ih sent
    have floor := Nat.le_trans page.floor higher
    refine ⟨page.owner, floor, List.subset_cons_of_subset _ page.origin, page.votes, ?_⟩
    intro v approval earlier
    rcases List.mem_cons.mp approval with rfl | old
    · exact False.elim (Nat.not_lt.mpr floor earlier)
    · exact page.approvals v old earlier
  | cast _ save ih =>
    simp [Disk.cast] at save
    obtain ⟨⟨higher, _, _⟩, rfl⟩ := save
    have page := ih sent
    have floor := Nat.le_trans page.floor higher
    refine ⟨page.owner, floor, page.origin, ?_, page.approvals⟩
    intro v vote earlier
    rcases List.mem_cons.mp vote with rfl | old
    · exact False.elim (Nat.not_lt.mpr floor earlier)
    · exact page.votes v old earlier

end QuorumKit.BPCon.History
