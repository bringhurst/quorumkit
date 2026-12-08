import QuorumKit.ClusterHistory.Model.Grants
import QuorumKit.ClusterHistory.Runtime.MembershipLog
import QuorumKit.ClusterHistory.Runtime.VoteStorage

/-!
# Write the first vote of a recovered campaign

A replica takes its election voters from the latest configuration on
disk or from the snapshot. It cannot send vote requests or lead until
it has synced the new term and self vote. A failed write can change
what reopens on disk. It cannot start a live ballot.
-/

namespace QuorumKit.ClusterHistory

structure CampaignWrite where
  durable : State
  live : Option ReplicaState

/-- Start with the voters recovered from the complete log records. The
host stops on a write error and cannot use the unsynced replica. -/
def writeCampaign (state : ReplicaState) (snapshot : Membership) (slots : List (Option Configuration))
    (self limit : UInt64) (write : VoteWrite) : Option CampaignWrite := do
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

/-- The only vote in the initial ballot is recorded in the durable term
and vote. This includes a campaign that wins with its first vote. -/
theorem writeCampaign_supports {state snapshot slots self limit write result live}
    (taken : writeCampaign state snapshot slots self limit write = some result) (running : result.live = some live) :
    write = .written ∧ ∃ campaign, live.role.ballot = some ((MembershipLog.recover snapshot slots).configuration, campaign) ∧
      result.durable.term = campaign.term ∧ result.durable.votedFor = some self ∧
      GrantHistory.Supported [⟨self, campaign.term, self⟩] campaign := by
  unfold writeCampaign at taken
  cases started : beginCampaign state (MembershipLog.recover snapshot slots).configuration self limit with
  | none => simp [started] at taken
  | some next =>
    cases write <;> simp [started] at taken <;> subst result
    all_goals simp at running
    subst live
    obtain ⟨campaign, ballot, candidate, votes, term, vote⟩ := beginCampaign_ballot started
    refine ⟨rfl, campaign, ballot, term.symm, vote, ?_⟩
    intro voter member
    have same : voter = self := by simpa [votes] using member
    simp [same, candidate]

end QuorumKit.ClusterHistory
