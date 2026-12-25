import QuorumKit.BPCon.History.Steps

/-!
# Which approval sends the instruction?

A approves Steve. B might sign anything. When C approves Steve, the
three statements could reach D. Count that last honest approval as
PCon's instruction. A fourth approval adds no instruction.

Map the messages as in Lamport, *Byzantizing Paxos by Refinement*,
§§5 and 8. Keep every old approval in the proof even if the voter
has replaced it on disk.
-/

namespace QuorumKit.BPCon.History

variable {α : Type} {group : Roster} {view : View group} {input : α → Prop}
  {w next : World α} {sent : PCon.Sends α} {p : Peer} {disk : Disk α} {v : Choice α}

/-- The sends visible to PCon. Only the instruction needs a quorum
of statements. Each accepted permission already carries its own proof. -/
def World.Has (w : World α) (view : View group) : PCon.Message α → Prop
  | .ask b => b ∈ w.requests
  | .promise i b => b ∈ (w.books i).reports.map Report.ballot
  | .permit b x => (⟨b, x⟩ : Choice α) ∈ w.cleared.map Permission.choice
  | .issue b x => view.Backed w.books .approval ⟨b, x⟩
  | .vote i b x => (⟨b, x⟩ : Choice α) ∈ (w.books i).votes

def Maps (view : View group) (w : World α) (sent : PCon.Sends α) : Prop :=
  ∀ m, m ∈ sent ↔ w.Has view m

/-- A concrete step sends zero or one abstract message. -/
inductive Move (view : View group) (input : α → Prop) (sent : PCon.Sends α) (next : World α) : Prop where
  | stay (same : Maps view next sent)
  | send (m : PCon.Message α) (enabled : PCon.Enabled view.abstractGroup input sent m)
      (after : Maps view next (m :: sent))

private theorem choice_eq {a : Ballot} {x : α} :
    (⟨a, x⟩ : Choice α) = v ↔ a = v.ballot ∧ x = v.name := by
  cases v
  simp

private theorem unchanged {β : Type} (f : Peer → β) (i p : Peer) :
    (if i = p then f p else f i) = f i := by
  split <;> simp_all

/-- Only the name on the new approval can gain a quorum. -/
private theorem gain {x : Choice α} :
    view.Backed (w.approve p disk v).books .approval x ↔
      (x = v ∧ view.Backed (w.approve p disk v).books .approval v) ∨ view.Backed w.books .approval x := by
  constructor
  · intro after
    by_cases same : x = v
    · exact .inl ⟨same, same ▸ after⟩
    obtain ⟨peers, quorum, heard⟩ := after
    refine .inr ⟨peers, quorum, ?_⟩
    intro i member
    by_cases changed : i = p <;>
      simpa [Book.sent, World.approve, World.write, changed, same] using heard i member
  · rintro (⟨rfl, enough⟩ | ⟨peers, quorum, heard⟩)
    · exact enough
    refine ⟨peers, quorum, ?_⟩
    intro i member
    by_cases changed : i = p
    · subst i
      simpa only [World.approve, World.write, ↓reduceIte, Book.sent] using
        List.mem_cons_of_mem v (heard p member)
    · simpa [World.approve, World.write, changed] using heard i member

private theorem approval (m : PCon.Message α) :
    (w.approve p disk v).Has view m ↔
      (m = .issue v.ballot v.name ∧ view.Backed (w.approve p disk v).books .approval v) ∨ w.Has view m := by
  cases m with
  | issue b x =>
    simp only [World.Has, PCon.Message.issue.injEq, ← choice_eq]
    exact gain
  | _ =>
    simp [World.Has, World.approve, World.write, apply_ite Book.reports, apply_ite Book.votes,
      unchanged (fun i => (w.books i).reports), unchanged (fun i => (w.books i).votes)]

namespace Maps

variable (map : Maps view w sent)
include map

theorem ask (b : Ballot) : Move view input sent { w with requests := b :: w.requests } := by
  refine .send (.ask b) (.ask b) ?_
  intro m
  rw [List.mem_cons, map]
  cases m <;> simp [World.Has]

theorem permit {request : Permission α}
    (legal : PCon.Enabled view.abstractGroup input sent (.permit request.choice.ballot request.choice.name)) :
    Move view input sent { w with cleared := request :: w.cleared } := by
  refine .send _ legal ?_
  intro m
  rw [List.mem_cons, map]
  cases m <;> simp [World.Has, choice_eq]

theorem promise {row : Report α}
    (legal : PCon.Enabled view.abstractGroup input sent (.promise p row.ballot)) :
    Move view input sent (w.promise p disk row) := by
  refine .send _ legal ?_
  intro m
  rw [List.mem_cons, map]
  cases m <;> simp [World.Has, World.promise, World.write, View.Backed, Book.sent,
    apply_ite Book.approvals, apply_ite Book.votes,
    unchanged (fun i => (w.books i).approvals), unchanged (fun i => (w.books i).votes)]
  rename_i i b
  by_cases same : i = p <;> simp [same, eq_comm]

theorem vote (legal : PCon.Enabled view.abstractGroup input sent (.vote p v.ballot v.name)) :
    Move view input sent (w.vote p disk v) := by
  refine .send _ legal ?_
  intro m
  rw [List.mem_cons, map]
  cases m <;> simp [World.Has, World.vote, World.write, View.Backed, Book.sent,
    apply_ite Book.approvals, apply_ite Book.reports,
    unchanged (fun i => (w.books i).approvals), unchanged (fun i => (w.books i).reports)]
  rename_i i b x
  by_cases same : i = p <;> simp [same, choice_eq]

/-- When the new approval fills the quorum, the old instruction would
need the same name. Send the instruction at most once. -/
theorem approve [DecidableEq α] (saved : (w.approve p disk v).Saved group)
    (permitted : PCon.Message.permit v.ballot v.name ∈ sent) :
    Move view input sent (w.approve p disk v) := by
  by_cases new : view.Backed (w.approve p disk v).books .approval v ∧
      PCon.Message.issue v.ballot v.name ∉ sent
  · refine .send (.issue v.ballot v.name) (.issue _ _ permitted ?_) ?_
    · intro x old
      have earlier : view.Backed w.books .approval ⟨v.ballot, x⟩ := (map _).mp old
      have both := view.one_instruction saved new.1 (gain.mpr (.inr earlier)) rfl
      exact new.2 ((congrArg Choice.name both).symm ▸ old)
    · intro m
      rw [List.mem_cons, map, approval, and_iff_left new.1]
  · refine .stay ?_
    intro m
    rw [approval, ← map]
    refine ⟨Or.inr, ?_⟩
    rintro (⟨rfl, enough⟩ | prior)
    · exact Classical.byContradiction (fun unused => new ⟨enough, unused⟩)
    · exact prior

end Maps

end QuorumKit.BPCon.History
