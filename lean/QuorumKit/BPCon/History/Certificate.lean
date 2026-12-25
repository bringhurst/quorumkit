import QuorumKit.BPCon.History.Acceptor

/-!
# What can three approvals prove?

B approves both names. Give ABC to one voter and BCD to another.
Each set of three must include C's real approval. Can the two sets
instruct the voters to choose different names in the same ballot?
See Lamport, *Byzantizing Paxos by Refinement*, §§3 and 5.
-/

namespace QuorumKit.BPCon.History

variable {α : Type} {group : Roster} {stage : Stage} {books : Peer → Book α}
  {x y : Choice α}

/-- A 2av and a 2b can name different customers on the same disk. -/
def Book.sent (book : Book α) : Stage → List (Choice α)
  | .approval => book.approvals
  | .vote => book.votes

namespace View

variable (view : View group)

/-- Authenticate each signature in this drawing. The proof allows
faulty signers to make any statement under their own names. -/
def Authentic (books : Peer → Book α) (rows : List (Statement stage α)) : Prop :=
  ∀ row ∈ rows, view.faulty row.peer = false → row.choice ∈ (books row.peer).sent stage

/-- An abstract quorum of honest senders backed this exact choice.
Only the proof knows which signers to count here. -/
def Backed (books : Peer → Book α) (stage : Stage) (v : Choice α) : Prop :=
  ∃ peers, view.abstractGroup.quorum peers ∧ ∀ p ∈ peers, v ∈ (books p).sent stage

variable [DecidableEq α]

theorem backed {rows : List (Statement stage α)} (authentic : view.Authentic books rows)
    (checked : group.matches x rows = true) : view.Backed books stage x := by
  obtain ⟨fields, enough⟩ := Bool.and_eq_true_iff.mp checked
  refine ⟨_, view.project enough, ?_⟩
  intro p member
  obtain ⟨present, honest⟩ := List.mem_filter.mp member
  obtain ⟨row, listed, rfl⟩ := List.mem_map.mp present
  have choice := of_decide_eq_true (List.all_eq_true.mp (Bool.and_eq_true_iff.mp fields).2 row listed)
  exact choice ▸ authentic row listed (by simpa using honest)

/-- Each honest voter approves at most one name in a ballot. This
makes a quorum of approvals act as a single PCon instruction. -/
theorem one_instruction (saved : ∀ p, Recorded group p (books p))
    (left : view.Backed books .approval x) (right : view.Backed books .approval y)
    (same : x.ballot = y.ballot) : x = y := by
  obtain ⟨a, first, approve⟩ := left
  obtain ⟨b, second, also⟩ := right
  obtain ⟨p, inA, inB⟩ := view.abstractGroup.meet a b first second
  exact (saved p).one_approval (approve p inA) (also p inB) same

end View
end QuorumKit.BPCon.History
