import QuorumKit.Raft.History.Client.ClientHistory

/-!
# Client ownership of committed commands

Each proposal comes from one request slot. This association survives
response, crash, and replay. A committed command from an unanswered
write therefore still has a client invocation.
-/

namespace QuorumKit.Raft.History.Client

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

    -- Answering one request changes the slot for that ID. Split off that case before
    -- carrying the other owners forward.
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

/-- A recorded reply names an answered slot and its committed proposal.
A read can observe a later index than its own no-op. -/
structure ReplySlot (state : State α) (reply : Reply α) (operation : Operation) (write : Proposal) : Prop where
  answered : state.requests reply.id = some ⟨operation, .answered write⟩
  committed : (committedEntries state.app.cluster.commits)[write.prior.length]? = some write.entry
  position : match operation with
    | .write _ => reply.result = .written ∧ reply.index = write.prior.length + 1
    | .read => (∃ value, reply.result = .value value) ∧ write.prior.length < reply.index

private theorem ReplySlot.follow {voters} {machine : Machine α} {before after action reply operation write}
    (slot : ReplySlot before reply operation write) (reached : Reached voters machine before)
    (taken : before.step voters machine action = some after) : ReplySlot after reply operation write := by
  have path : Continues voters machine before after := .next .here action taken
  have grows := path.cluster_continues.committed_entries_grow reached.application_reached.cluster_reached
  obtain ⟨suffix, same⟩ := grows
  have fits := (List.getElem?_eq_some_iff.mp slot.committed).choose
  refine ⟨reached.answered_stays slot.answered taken, ?_, ?_⟩
  · rw [← same, List.getElem?_append_left fits]
    exact slot.committed
  · cases operation <;> exact slot.position

private theorem new_reply_slot {voters} {machine : Machine α} {before after id}
    (reached : Reached voters machine before) (taken : before.step voters machine (.respond id) = some after) :
    ∃ operation write reply, reply.id = id ∧ before.requests id = some ⟨operation, .submitted write⟩ ∧
      after.replies = reply :: before.replies ∧ ReplySlot after reply operation write := by
  obtain ⟨operation, write, entry, submitted, answered, applied, term, added⟩ := response_source taken

  -- Follow the application step down to Raft. The committed entry ties this reply to its
  -- original write.
  have known := reached.application_reached
  have cluster := known.cluster_reached
  have inLog := known.applied_entry_is_committed applied
  obtain ⟨original, proposed, offset, stored⟩ := cluster.committed_entry_was_proposed inLog
  have owns := Owners.reached reached
  have writeOwned : before.proposalFor id = some write := by simp [State.proposalFor, submitted, Phase.proposal]
  have same := cluster.proposals_same_term_index original write proposed (owns.member id write writeOwned)
    ((congrArg Entry.term stored).trans term) offset
  rw [same] at stored
  have committed : (committedEntries after.app.cluster.commits)[write.prior.length]? = some write.entry := by
    rw [response_keeps_application taken, stored]
    exact inLog
  cases operation with
  | write value => exact ⟨.write value, write, _, rfl, submitted, added, answered, committed, rfl, rfl⟩
  | read =>
    have fits := (List.getElem?_eq_some_iff.mp applied).choose
    exact ⟨.read, write, _, rfl, submitted, added, answered, committed, ⟨_, rfl⟩, fits⟩

/-- Each request replies once at most. Its answer and proposal stay
associated with the same slot through later activity. -/
theorem Reached.reply_slots {voters} {machine : Machine α} {state} (reached : Reached voters machine state) :
    (state.replies.map Reply.id).Nodup ∧
      ∀ reply, reply ∈ state.replies → ∃ operation write, ReplySlot state reply operation write := by
  induction reached with
  | initial => simp
  | @next before after prior action taken ih =>
    have previous (reply) (old : reply ∈ before.replies) : ∃ operation write, ReplySlot after reply operation write := by
      obtain ⟨operation, write, slot⟩ := ih.2 reply old
      exact ⟨operation, write, slot.follow prior taken⟩
    have same := step_replies taken
    cases action with
    | drive _ | invoke _ | submit _ _ => exact ⟨same.symm ▸ ih.1, fun reply member => previous reply (same ▸ member)⟩
    | respond id =>
      obtain ⟨operation, write, reply, replyId, submitted, added, slot⟩ := new_reply_slot prior taken
      constructor
      · rw [added, List.map_cons, replyId, List.nodup_cons]
        refine ⟨?_, ih.1⟩
        intro used
        obtain ⟨old, oldMember, oldId⟩ := List.mem_map.mp used
        obtain ⟨_, _, oldSlot⟩ := ih.2 old oldMember
        have conflict := oldSlot.answered
        rw [oldId, submitted] at conflict
        cases conflict
      · intro other member
        rw [added, List.mem_cons] at member
        rcases member with rfl | old
        · exact ⟨operation, write, slot⟩
        · exact previous other old

end QuorumKit.Raft.History.Client
