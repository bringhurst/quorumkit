import QuorumKit.BPCon.History.Mapping

/-!
# Can a coordinator undo a decision by hiding the last vote?

A, B and C signed for Steve. B denies it. D sees only the promises
for the next ballot. Erase B from the drawing. The votes of A and C
still settle it in PCon. Every later permission must protect Steve.

Follow Lamport, *Byzantizing Paxos by Refinement*, §8. A decision
visible to a BPCon learner implies a PCon decision. The proof never
asks a learner to identify the honest voters.
-/

namespace QuorumKit.BPCon.History

variable {α : Type} {group : Roster} {view : View group} {input : α → Prop}
  {w next : World α} {sent : PCon.Sends α} {p : Peer} {b : Ballot} {v : Choice α}
  [DecidableEq α]

namespace Run

variable (run : Run view input w)
include run

/-- Recover the three premises of the 1c check from the promise-time
page. A later vote can no longer change what the promise covered. -/
private theorem genuine (map : Maps view w sent) {row : Report α}
    (signed : row ∈ (w.books row.peer).reports) : Genuine sent row.ballot row := by
  have page := (run.saved row.peer).page signed
  constructor
  · exact (map _).mpr (List.mem_map.mpr ⟨row, signed, rfl⟩)
  · intro d lower x vote
    have saved : (⟨d, x⟩ : Choice α) ∈ (w.books row.peer).votes := (map _).mp vote
    obtain ⟨latest, found, old⟩ := page.votes _ saved lower
    refine ⟨latest, found, ?_⟩
    rcases old with earlier | same
    · exact .inl earlier
    · exact .inr ⟨congrArg Choice.ballot same, congrArg Choice.name same⟩
  · intro choice member
    obtain ⟨request, heard, same⟩ := run.permitted (page.origin member)
    exact (map _).mpr (List.mem_map.mpr ⟨request, heard, same⟩)

private theorem promise (map : Maps view w sent) {disk : Disk α} {row : Report α}
    (asked : b ∈ w.requests) (save : (w.books p).disk.prepare p b = some (disk, row)) :
    Move view input sent (w.promise p disk row) := by
  simp [Disk.prepare] at save
  obtain ⟨higher, rfl, rfl⟩ := save
  refine map.promise (.promise p b ((map _).mpr asked) ?_ ?_)
  · intro d prior
    obtain ⟨old, member, rfl⟩ := List.mem_map.mp ((map _).mp prior)
    exact Nat.lt_of_le_of_lt ((run.saved p).page member).floor higher
  · intro d x prior
    exact Nat.lt_of_le_of_lt ((run.saved p).vote_floor (x := ⟨d, x⟩) ((map _).mp prior)) higher

private theorem permit (map : Maps view w sent) {request : Permission α}
    (applicant : input request.choice.name) (signed : view.Reports w request.proof)
    (checked : request.proof.check group request.choice.ballot request.choice.name = true) :
    Move view input sent { w with cleared := request :: w.cleared } := by
  refine map.permit (view.permits applicant ?_ checked)
  intro row listed honest
  have fields := (Bool.and_eq_true_iff.mp (Bool.and_eq_true_iff.mp checked).1).2
  have valid := List.all_eq_true.mp fields row listed
  have same : row.ballot = request.choice.ballot := by
    simp [Report.valid] at valid
    exact valid.1.1.1
  exact same ▸ run.genuine map (signed row listed honest)

private theorem vote (map : Maps view w sent) {disk : Disk α} {approvals : List (Approval α)}
    (signed : view.Authentic w.books approvals) (save : (w.books p).disk.cast group v approvals = some disk) :
    Move view input sent (w.vote p disk v) := by
  simp [Disk.cast] at save
  obtain ⟨⟨floor, fresh, checked⟩, _⟩ := save
  refine map.vote (.vote p _ _ ((map _).mpr (view.backed signed checked)) ?_ ?_)
  · intro d prior
    obtain ⟨row, member, rfl⟩ := List.mem_map.mp ((map _).mp prior)
    exact Nat.le_trans ((run.saved p).page member).floor floor
  · intro d x prior
    exact (run.saved p).vote_before (x := ⟨d, x⟩) fresh ((map _).mp prior)

/-- One BPCon event extends the mapped history by at most one legal
PCon send. This works for any order in which the earlier sends arose. -/
theorem move (map : Maps view w sent) (event : Step view input w next) : Move view input sent next := by
  have after := event.saved run.saved
  cases event with
  | ask b => exact map.ask b
  | promise _ _ _ _ _ asked save => exact run.promise map asked save
  | permit _ applicant signed checked => exact run.permit map applicant signed checked
  | approve _ request _ _ heard _ =>
    exact map.approve after ((map _).mpr (List.mem_map.mpr ⟨request, heard, rfl⟩))
  | vote _ _ _ _ _ signed save => exact run.vote map signed save

/-- Each finite execution maps to a PCon execution. -/
theorem projects : ∃ sent, PCon.Run view.abstractGroup input sent ∧ Maps view w sent := by
  induction run with
  | start =>
    refine ⟨[], .start, ?_⟩
    intro m
    cases m <;> simp [World.Has]
    rintro ⟨peers, enough, approvals⟩
    obtain ⟨i, member, _⟩ := view.abstractGroup.meet peers peers enough enough
    exact (List.not_mem_nil (a := _) (approvals i member))
  | step prior event ih =>
    obtain ⟨sent, legal, map⟩ := ih
    cases prior.move map event with
    | stay same => exact ⟨sent, legal, same⟩
    | send m enabled after => exact ⟨m :: sent, .send legal enabled, after⟩

end Run

/-- A correct learner accepts a set of signed votes from one drawing. -/
def Learned (view : View group) (w : World α) (v : Choice α) : Prop :=
  ∃ votes, view.Authentic w.books votes ∧ group.learned v votes = true

theorem Learned.keep (learned : Learned view w v) (event : Step view input w next) :
    Learned view next v := by
  obtain ⟨votes, signed, checked⟩ := learned
  exact ⟨votes, signed.keep event, checked⟩

/-- The honest signers suffice to settle the abstract drawing. -/
theorem Learned.chosen (learned : Learned view w v) (map : Maps view w sent) :
    PCon.Chosen view.abstractGroup sent v.ballot v.name := by
  obtain ⟨votes, signed, checked⟩ := learned
  obtain ⟨peers, quorum, voted⟩ := view.backed signed (x := v) checked
  exact ⟨peers, quorum, fun i member => (map _).mpr (voted i member)⟩

theorem Run.agreement (run : Run view input w) {x y : Choice α}
    (first : Learned view w x) (second : Learned view w y) : x.name = y.name := by
  obtain ⟨_, legal, map⟩ := run.projects
  exact legal.agreement (first.chosen map) (second.chosen map)

theorem Run.validity (run : Run view input w) (learned : Learned view w v) : input v.name := by
  obtain ⟨_, legal, map⟩ := run.projects
  exact legal.validity (learned.chosen map)

end QuorumKit.BPCon.History
