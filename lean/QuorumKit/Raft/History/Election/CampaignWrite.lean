import QuorumKit.Raft.History.Model.Grants
import QuorumKit.Raft.History.Membership.MembershipLog
import QuorumKit.Raft.History.Persistence.VoteStorage

/-!
# Write the first vote of a recovered campaign

A replica takes its election voters from the latest configuration on
disk or from the snapshot. It cannot send vote requests or lead until
it has synced the new term and self vote. A failed write can change
what reopens on disk. It cannot start a live ballot.
-/

namespace QuorumKit.Raft.History

structure CampaignWrite where
  durable : State
  live : Option ReplicaState

/-- Start with the voters recovered from the complete log records. The
host stops on a write error and cannot use the unsynced replica. -/
def writeCampaign (state : ReplicaState) (snapshot : Membership) (slots : List (Option Configuration))
    (self limit : UInt64) (write : VoteWrite) : Option CampaignWrite := do
  -- Start with the snapshot voters and replay the configuration records. The last list on
  -- disk decides who gets a ballot.
  let voters := MembershipLog.recover snapshot slots
  let next ← beginCampaign state voters.configuration self limit
  some (match write with
    | .written => ⟨next.hard, some next⟩
    | .lost => ⟨state.hard, none⟩
    | .survived => ⟨next.hard, none⟩)

/-- A failed self vote never makes a live campaign available. -/
theorem writeCampaign_stops {state snapshot slots self limit write result}
    (taken : writeCampaign state snapshot slots self limit write = some result) (failed : write ≠ .written) :
    result.live = none := by
  unfold writeCampaign at taken
  cases started : beginCampaign state (MembershipLog.recover snapshot slots).configuration self limit with
  | none => simp [started] at taken
  | some next =>
    cases write with
    | written => exact (failed rfl).elim
    | lost | survived => simpa [started] using congrArg (fun output => output.map CampaignWrite.live) taken.symm

private theorem beginCampaign_hard_state {state next : ReplicaState} {configuration : Configuration} {self limit : Peer}
    (started : beginCampaign state configuration self limit = some next) :
    state.hard.term < next.hard.term ∧ next.hard.votedFor = some self ∧
      next.hard.lastLogIndex = state.hard.lastLogIndex ∧ next.hard.lastLogTerm = state.hard.lastLogTerm := by
  unfold beginCampaign at started
  split at started
  · contradiction
  · split at started
    · cases election : startElection state.hard configuration self limit with
      | none => simp [election] at started
      | some pair =>
        obtain ⟨hard, campaign⟩ := pair
        simp [election] at started
        subst next
        obtain ⟨raised, _, _, vote⟩ := startElection_raises_term _ _ _ _ _ _ election
        exact ⟨raised, vote, startElection_keeps_tip election⟩
    · contradiction

/-- An attempted self vote either leaves the old pair or writes a vote
in a later term. This includes a write that survives on a stopped node. -/
theorem writeCampaign_disk {state snapshot slots self limit write result}
    (taken : writeCampaign state snapshot slots self limit write = some result) :
    match write with
    | .lost => result.durable = state.hard
    | .written | .survived => state.hard.term < result.durable.term ∧ result.durable.votedFor = some self := by
  -- Imagine cutting power here. Which vote does the next campaign find on disk?
  unfold writeCampaign at taken
  cases started : beginCampaign state (MembershipLog.recover snapshot slots).configuration self limit with
  | none => simp [started] at taken
  | some next =>
    cases write <;> simp [started] at taken <;> subst result
    · obtain ⟨term, vote, _⟩ := beginCampaign_hard_state started
      exact ⟨term, vote⟩
    · rfl
    · obtain ⟨term, vote, _⟩ := beginCampaign_hard_state started
      exact ⟨term, vote⟩

/-- The term and vote can change. None of the write outcomes changes
which log tip is on disk. -/
theorem writeCampaign_keeps_tip {state snapshot slots self limit write result}
    (taken : writeCampaign state snapshot slots self limit write = some result) :
    result.durable.lastLogIndex = state.hard.lastLogIndex ∧ result.durable.lastLogTerm = state.hard.lastLogTerm := by
  unfold writeCampaign at taken
  cases started : beginCampaign state (MembershipLog.recover snapshot slots).configuration self limit with
  | none => simp [started] at taken
  | some next =>
    cases write <;> simp [started] at taken <;> subst result
    · exact (beginCampaign_hard_state started).2.2
    · exact ⟨rfl, rfl⟩
    · exact (beginCampaign_hard_state started).2.2

theorem writeCampaign_candidate_waits {state snapshot slots self limit write result live voters campaign}
    (taken : writeCampaign state snapshot slots self limit write = some result) (running : result.live = some live)
    (role : live.role = .candidate voters campaign) : elected voters campaign ≠ true := by
  unfold writeCampaign at taken
  cases started : beginCampaign state (MembershipLog.recover snapshot slots).configuration self limit with
  | none => simp [started] at taken
  | some next =>
    cases write <;> simp [started] at taken <;> subst result <;> simp at running
    exact beginCampaign_candidate_waits started (running.symm ▸ role)

/-- The only vote in the initial ballot is recorded in the durable term
and vote. This includes a campaign that wins with its first vote. -/
theorem writeCampaign_supports {state snapshot slots self limit write result live}
    (taken : writeCampaign state snapshot slots self limit write = some result) (running : result.live = some live) :
    write = .written ∧ ∃ campaign, live.role.ballot = some ((MembershipLog.recover snapshot slots).configuration, campaign) ∧
      result.durable.term = campaign.term ∧ result.durable.votedFor = some self ∧
      GrantHistory.Supported [⟨self, campaign.term, self⟩] campaign ∧
      live.hard = result.durable ∧ campaign.candidate = self := by
  unfold writeCampaign at taken
  cases started : beginCampaign state (MembershipLog.recover snapshot slots).configuration self limit with
  | none => simp [started] at taken
  | some next =>
    cases write <;> simp [started] at taken <;> subst result
    all_goals simp at running
    subst live
    obtain ⟨campaign, ballot, candidate, votes, term, vote⟩ := beginCampaign_ballot started
    refine ⟨rfl, campaign, ballot, term.symm, vote, ?_, rfl, candidate⟩
    intro voter member
    have same : voter = self := by simpa [votes] using member
    simp [same, candidate]

end QuorumKit.Raft.History
