import QuorumKit.ClusterHistory.ClientHistory

/-!
# Client ownership of committed commands

Each proposal comes from one request slot. This association survives
response, crash, and replay. A committed command from an unanswered
write therefore still has a client invocation.
-/

namespace QuorumKit.ClusterHistory.Client

private theorem proposal_update {voters} {machine : Machine α} {before after action}
    (reached : Reached voters machine before) (taken : before.step voters machine action = some after) :
    (after.app.cluster.proposals = before.app.cluster.proposals ∧
      ∀ id, after.proposalFor id = before.proposalFor id) ∨
    ∃ id write, after.app.cluster.proposals = write :: before.app.cluster.proposals ∧
      write ∉ before.app.cluster.proposals ∧ before.proposalFor id = none ∧
      after.proposalFor id = some write ∧ ∀ other, other ≠ id → after.proposalFor other = before.proposalFor other := by
  have history := step_proposals taken
  have slot (id : Nat) := request_slot taken id
  cases action with
  | drive _ =>
    exact .inl ⟨history, fun id => by simp only [State.proposalFor, (slot id).2]⟩
  | invoke operation =>
    refine .inl ⟨history, ?_⟩
    intro id
    have assigned := (slot id).2
    by_cases same : id = before.nextId
    · subst id
      have fresh : before.requests before.nextId = none := reached.next_slot_unused
      simp [State.proposalFor, assigned, fresh, Phase.proposal]
    · rw [ite_eq_right same] at assigned
      simp only [State.proposalFor, assigned]
  | submit id peer =>
    obtain ⟨_, write, invoked, submitted, _, fresh, stored⟩ := submission_source reached taken
    refine .inr ⟨id, write, stored, fresh, ?_, ?_, ?_⟩
    · simp [State.proposalFor, invoked, Phase.proposal]
    · simp [State.proposalFor, submitted, Phase.proposal]
    · intro other different
      simp only [State.proposalFor, (slot other).2 different]
  | respond answered =>
    refine .inl ⟨history, ?_⟩
    intro id
    have assigned := (slot id).2
    by_cases same : id = answered
    · rw [ite_eq_left same] at assigned
      obtain ⟨_, _, old, new⟩ := assigned
      simp [State.proposalFor, old, new, Phase.proposal]
    · rw [ite_eq_right same] at assigned
      simp only [State.proposalFor, assigned]

private structure Owners (state : State α) : Prop where
  member : ∀ id write, state.proposalFor id = some write → write ∈ state.app.cluster.proposals
  slot : ∀ write, write ∈ state.app.cluster.proposals → ∃ id, state.proposalFor id = some write
  unique : ∀ id other write, state.proposalFor id = some write → state.proposalFor other = some write → other = id

private theorem Owners.reached {voters} {machine : Machine α} {state}
    (reached : Reached voters machine state) : Owners state := by
  induction reached with
  | initial =>
    constructor <;> simp [State.proposalFor]
  | @next before after prior _ taken ih =>
    rcases proposal_update prior taken with ⟨same, unchanged⟩ | ⟨id, write, history, fresh, vacant, stored, others⟩
    · exact ⟨fun id write assigned => same.symm ▸ ih.member id write (unchanged id ▸ assigned),
        fun write member => by simpa only [unchanged] using ih.slot write (same ▸ member),
        fun id other write a b => ih.unique id other write (unchanged id ▸ a) (unchanged other ▸ b)⟩
    · constructor
      · intro other proposal assigned
        rw [history]
        by_cases same : other = id
        · subst other
          cases Option.some.inj (assigned.symm.trans stored)
          exact List.mem_cons_self
        · exact List.mem_cons_of_mem _ (ih.member other proposal (others other same ▸ assigned))
      · intro proposal member
        rw [history, List.mem_cons] at member
        rcases member with rfl | old
        · exact ⟨id, stored⟩
        · obtain ⟨owner, assigned⟩ := ih.slot proposal old
          have different : owner ≠ id := by
            intro same
            subst owner
            rw [vacant] at assigned
            contradiction
          exact ⟨owner, (others owner different).symm ▸ assigned⟩
      · intro first second proposal a b
        by_cases same : second = first
        · exact same
        · exfalso
          by_cases firstWrote : first = id
          · subst first
            cases Option.some.inj (a.symm.trans stored)
            exact fresh (ih.member second _ (others second same ▸ b))
          · have firstOld := others first firstWrote ▸ a
            by_cases secondWrote : second = id
            · subst second
              cases Option.some.inj (b.symm.trans stored)
              exact fresh (ih.member first _ firstOld)
            · exact same (ih.unique first second proposal firstOld (others second secondWrote ▸ b))

/-- Every committed index names the proposal for one request slot. This
includes an unanswered request whose write reached the committed log. -/
theorem Reached.committed_owner {voters} {machine : Machine α} {state} (reached : Reached voters machine state)
    {offset : Nat} {entry : Entry} (committed : (committedEntries state.app.cluster.commits)[offset]? = some entry) :
    ∃ id write, state.proposalFor id = some write ∧ write.prior.length = offset ∧ write.entry = entry ∧
      ∀ other otherWrite, state.proposalFor other = some otherWrite → otherWrite.prior.length = offset →
        otherWrite.entry.term = entry.term → other = id := by
  have cluster := reached.application_reached.cluster_reached
  obtain ⟨write, proposed, index, command⟩ := cluster.committed_entry_was_proposed committed
  have owners := Owners.reached reached
  obtain ⟨id, owned⟩ := owners.slot write proposed
  refine ⟨id, write, owned, index, command, ?_⟩
  intro other otherWrite otherOwned otherIndex term
  have same := cluster.proposals_same_term_index otherWrite write (owners.member other otherWrite otherOwned) proposed
    (term.trans (congrArg Entry.term command).symm) (otherIndex.trans index.symm)
  exact owners.unique id other write owned (same ▸ otherOwned)

end QuorumKit.ClusterHistory.Client
