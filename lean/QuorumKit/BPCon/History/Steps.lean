import QuorumKit.BPCon.History.Certificate
import QuorumKit.BPCon.History.Justification

/-!
# Which steps can a dishonest coordinator take?

Send a 1a for any ballot. Send two 1c messages with the same blank
pages. B can add a made-up report or sign both names. Which steps
still need an honest voter to make a new entry on disk?

Model one drawing with fixed identities. Give the coordinator every choice
of message. Let each recipient check who signed each page,
as in Lamport, *Byzantizing Paxos by Refinement*, §§5 and 6.1.
-/

namespace QuorumKit.BPCon.History

/-- The proof remembers messages that can arrive again. Only a voter's
own disk survives locally. A crash, omission or failed check changes
none of these facts. -/
structure World (α : Type) where
  requests : List Ballot := []
  cleared : List (Permission α) := []
  books : Peer → Book α := fun _ => {}

variable {α : Type} {group : Roster} {view : View group} {input : α → Prop}
  {w next : World α}

namespace World

def write (w : World α) (p : Peer) (book : Book α) : World α :=
  { w with books := fun i => if i = p then book else w.books i }

def promise (w : World α) (p : Peer) (disk : Disk α) (row : Report α) : World α :=
  w.write p { w.books p with disk, reports := row :: (w.books p).reports }

def approve (w : World α) (p : Peer) (disk : Disk α) (v : Choice α) : World α :=
  w.write p { w.books p with disk, approvals := v :: (w.books p).approvals }

def vote (w : World α) (p : Peer) (disk : Disk α) (v : Choice α) : World α :=
  w.write p { w.books p with disk, votes := v :: (w.books p).votes }

def Saved (w : World α) [DecidableEq α] (group : Roster) : Prop :=
  ∀ p, Recorded group p (w.books p)

end World

/-- An honest 1b must have left that signer's disk. A faulty voter can
sign any page, send different pages to different coordinators or stay silent. -/
def View.Reports (view : View group) (w : World α) (proof : Justification α) : Prop :=
  ∀ row ∈ proof.reports, view.faulty row.peer = false → row ∈ (w.books row.peer).reports

variable [DecidableEq α]

/-- Count a successful check of a 1c as a permission. Anyone
can relay that same proof. Only honest identities change the books.
A faulty identity's statements are always available under its own name. -/
inductive Step (view : View group) (input : α → Prop) (w : World α) : World α → Prop where
  | ask (b : Ballot) : Step view input w { w with requests := b :: w.requests }
  | promise (p : Peer) (b : Ballot) (disk row) (honest : view.faulty p = false)
      (asked : b ∈ w.requests) (save : (w.books p).disk.prepare p b = some (disk, row)) :
      Step view input w (w.promise p disk row)
  | permit (request : Permission α) (applicant : input request.choice.name)
      (signed : view.Reports w request.proof)
      (checked : request.proof.check group request.choice.ballot request.choice.name = true) :
      Step view input w { w with cleared := request :: w.cleared }
  | approve (p : Peer) (request : Permission α) (disk) (honest : view.faulty p = false)
      (heard : request ∈ w.cleared) (save : (w.books p).disk.approve group request = some disk) :
      Step view input w (w.approve p disk request.choice)
  | vote (p : Peer) (v : Choice α) (approvals disk) (honest : view.faulty p = false)
      (signed : view.Authentic w.books approvals)
      (save : (w.books p).disk.cast group v approvals = some disk) :
      Step view input w (w.vote p disk v)

inductive Run (view : View group) (input : α → Prop) : World α → Prop where
  | start : Run view input {}
  | step {w next : World α} (before : Run view input w) (event : Step view input w next) :
      Run view input next

private theorem World.Saved.write {p : Peer} {book : Book α} (saved : w.Saved group)
    (new : Recorded group p book) : (w.write p book).Saved group := by
  intro i
  by_cases same : i = p
  · simpa [World.write, same] using new
  · simpa [World.write, same] using saved i

theorem Step.saved (event : Step view input w next) (before : w.Saved group) : next.Saved group := by
  cases event with
  | ask | permit => exact before
  | promise p _ _ _ _ _ save => exact before.write (.prepare (before p) save)
  | approve p _ _ _ _ save => exact before.write (.approve (before p) save)
  | vote p _ _ _ _ _ save => exact before.write (.cast (before p) save)

/-- A delayed statement stays authentic after the signer replaces its
local copy. A later certificate can still include that statement. -/
theorem View.Authentic.keep {stage : Stage} {rows : List (Statement stage α)}
    (signed : view.Authentic w.books rows) (event : Step view input w next) :
    view.Authentic next.books rows := by
  intro row member honest
  have earlier := signed row member honest
  cases event with
  | ask | permit => exact earlier
  | promise p _ _ _ _ _ _ | approve p _ _ _ _ _ | vote p _ _ _ _ _ _ =>
    by_cases same : row.peer = p <;> cases stage <;>
      simp [World.promise, World.approve, World.vote, World.write, same, Book.sent] at earlier ⊢ <;>
      first | exact earlier | exact .inr earlier

theorem Run.saved (run : Run view input w) : w.Saved group := by
  induction run with
  | start => exact fun _ => .empty
  | step _ event ih => exact event.saved ih

/-- An approval on any old page came from a permission the voter checked. -/
theorem Run.permitted (run : Run view input w) {p : Peer} {v : Choice α}
    (sent : v ∈ (w.books p).approvals) : ∃ r ∈ w.cleared, r.choice = v := by
  induction run with
  | start => contradiction
  | step _ event ih =>
    cases event with
    | ask => exact ih sent
    | permit =>
      obtain ⟨r, heard, same⟩ := ih sent
      exact ⟨r, List.mem_cons_of_mem _ heard, same⟩
    | promise i _ _ _ _ _ _ | vote i _ _ _ _ _ _ =>
      apply ih
      by_cases same : p = i <;> simpa [World.promise, World.vote, World.write, same] using sent
    | approve i request _ _ heard _ =>
      by_cases same : p = i
      · simp [World.approve, World.write, same] at sent
        rcases sent with rfl | old
        · exact ⟨request, heard, rfl⟩
        · exact ih (same.symm ▸ old)
      · exact ih (by simpa [World.approve, World.write, same] using sent)

end QuorumKit.BPCon.History
