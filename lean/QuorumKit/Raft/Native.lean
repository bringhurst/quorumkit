import QuorumKit.Raft.Snapshot
import QuorumKit.Raft.Capture.Demand
import QuorumKit.Raft.Capture.Grace
import QuorumKit.Raft.AppendProbe

/-!
# Native entry points

Marshal C values into Lean transitions. The host performs writes, sends
messages, and applies committed entries. Its durability and ordering
obligations still apply when it calls through C.
-/

namespace QuorumKit.Raft.Native

@[export quorumkit_lean_create]
def create (term : UInt64) (hasVote : Bool) (votedFor lastLogTerm lastLogIndex : UInt64) : ReplicaState :=
  { hard := { term, votedFor := if hasVote then some votedFor else none, lastLogTerm, lastLogIndex },
    role := .follower }

@[export quorumkit_lean_request_vote]
def requestVote (state : ReplicaState) (term candidate lastLogTerm lastLogIndex : UInt64) : ReplicaState × Bool :=
  receiveVote state { term, candidate, lastLogTerm, lastLogIndex }

@[export quorumkit_lean_pre_vote]
def checkPreVote (state : ReplicaState) (term lastLogTerm lastLogIndex : UInt64) : Bool :=
  preVote state.hard { term, candidate := 0, lastLogTerm, lastLogIndex }

private def configurationOf (voters oldVoters : Array UInt64) : Configuration :=
  -- The C caller uses an empty second array for a stable configuration.
  if oldVoters.isEmpty then .stable voters.toList else .joint oldVoters.toList voters.toList

/-- Check a proposed list with the same voter rules as an election. -/
@[export quorumkit_lean_can_lose]
def canLose (voters oldVoters available : Array UInt64) (losses : UInt64) : Bool :=
  let configuration := configurationOf voters oldVoters
  validConfiguration configuration && Raft.canLose configuration available.toList.contains losses.toNat

@[export quorumkit_lean_begin_campaign]
def begin (state : ReplicaState) (self maxTerm : UInt64) (voters oldVoters : Array UInt64) : ReplicaState × Bool :=
  match beginCampaign state (configurationOf voters oldVoters) self maxTerm with
  | none => (state, false)
  | some next => (next, true)

@[export quorumkit_lean_begin_pre_campaign]
def beginPre (state : ReplicaState) (self maxTerm round : UInt64) (voters oldVoters : Array UInt64) :
    ReplicaState × Bool :=
  match beginPreCampaign state (configurationOf voters oldVoters) self maxTerm round with
  | none => (state, false)
  | some next => (next, true)

@[export quorumkit_lean_pre_vote_reply]
def preVoteReply (state : ReplicaState) (round peer requestTerm term : UInt64) (granted : Bool) : ReplicaState :=
  receivePreVoteReply state round { peer, requestTerm, term, granted }

@[export quorumkit_lean_pre_vote_term]
def preVoteTerm (state : ReplicaState) : UInt64 := (state.preCampaign.map (·.campaign.term)).getD 0

@[export quorumkit_lean_pre_vote_round]
def preVoteRound (state : ReplicaState) : UInt64 := (state.preCampaign.map (·.round)).getD 0

@[export quorumkit_lean_vote_reply]
def voteReply (state : ReplicaState) (peer requestTerm term : UInt64) (granted : Bool) : ReplicaState :=
  receiveVoteReply state { peer, requestTerm, term, granted }

@[export quorumkit_lean_observe_term]
def observe (state : ReplicaState) (term : UInt64) : ReplicaState := observeTerm state term

@[export quorumkit_lean_hear_leader]
def heard (state : ReplicaState) (term : UInt64) : ReplicaState := hearLeader state term

@[export quorumkit_lean_install_snapshot]
def install (state : ReplicaState) (committed index term boundaryTerm : UInt64) : ReplicaState × UInt8 :=
  -- A zero boundary term means the host has no local term for this index.
  let boundary := if boundaryTerm = 0 then none else some boundaryTerm
  match installSnapshot state committed index term boundary with
  | none => (state, 0)
  | some (next, keep) => (next, if keep then 2 else 1)

/-- The ABI uses zero for an absent boundary. A zero term on disk has
the same effect because a snapshot cannot end in term zero. -/
theorem install_projects (state : ReplicaState) (committed index term : UInt64) (boundary : Option UInt64) :
    install state committed index term (boundary.getD 0) =
      match installSnapshot state committed index term boundary with
      | none => (state, 0)
      | some (next, keep) => (next, if keep then 2 else 1) := by
  cases boundary with
  | none => rfl
  | some entry =>
    by_cases absent : entry = 0
    · subst entry
      cases role : state.role <;> simp [install, installSnapshot, role]
      by_cases zero : term = 0
      · simp [zero]
      · simp [Ne.symm zero]
    · simp [install, absent]

theorem install_outcome {state next : ReplicaState} {committed index term : UInt64} {boundary : Option UInt64}
    {keep : Bool} (result : install state committed index term (boundary.getD 0) = (next, if keep then 2 else 1)) :
    installSnapshot state committed index term boundary = some (next, keep) := by
  rw [install_projects] at result
  cases planned : installSnapshot state committed index term boundary with
  | none => cases keep <;> simp [planned] at result
  | some plan =>
    obtain ⟨replica, kept⟩ := plan
    cases keep <;> cases kept <;> simp [planned] at result ⊢ <;> exact result

@[export quorumkit_lean_snapshot_state]
def snapshotState (result : ReplicaState × UInt8) : ReplicaState := result.1

@[export quorumkit_lean_snapshot_edit]
def snapshotEdit (result : ReplicaState × UInt8) : UInt8 := result.2

/-- An enabled zero still reaches the policy check. Keep a measured zero
separate from a missing byte index. -/
def optionalCount (enabled : Bool) (value : UInt64) : Option Nat :=
  if enabled then some value.toNat else none

/-- Interpret one call to `quorumkit_raft_plan_snapshot`. Unknown change
and request tags cannot select a capture. -/
@[export quorumkit_lean_snapshot_plan]
def snapshotPlan (entries bytes age gap base applied size oldest now : UInt64)
    (byCount bySize byAge known : Bool) (change request : UInt8) : Capture.Decision := Id.run do
  let p : Capture.Policy := ⟨optionalCount byCount entries, optionalCount bySize bytes,
    optionalCount byAge age, gap.toNat⟩
  let changed : Capture.Change ← match change with
    | 0 => pure .quiet
    | 1 => pure .recovered
    | 2 => pure (.since oldest.toNat)
    | _ => return .invalid
  let sample : Capture.Sample := ⟨base.toNat, applied.toNat, optionalCount known size, changed, now.toNat⟩
  return match request with
    | 0 => Capture.choose p sample .routine
    | 1 => Capture.choose p sample .manual
    | 2 => Capture.choose p sample .pressure
    | _ => .invalid

@[export quorumkit_lean_snapshot_action]
def snapshotAction : Capture.Decision → UInt8
  | .invalid => 0
  | .unchanged => 1
  | .clockLimit => 2
  | .wait _ false => 3
  | .wait _ true => 4
  | .capture .manual => 5
  | .capture .pressure => 6
  | .capture .recovered => 7
  | .capture .age => 8
  | .capture .entries => 9
  | .capture .bytes => 10

/-- A scheduled deadline is strictly in the future. Zero means no alarm. -/
@[export quorumkit_lean_snapshot_deadline]
def snapshotDeadline : Capture.Decision → UInt64
  | .wait (some tick) _ => tick.toUInt64
  | _ => 0

/-- The host owns the worker lease and observes the durable base. Pass
one current sample to the rule before queuing a caller's minimum. -/
@[export quorumkit_lean_snapshot_order]
def snapshotOrder (base applied running wanted minimum : UInt64) : Capture.Order :=
  let d : Capture.Demand := ⟨base.toNat, applied.toNat, running.toNat, wanted.toNat⟩
  d.request minimum.toNat

@[export quorumkit_lean_snapshot_place]
def snapshotPlace (order : Capture.Order) : UInt8 :=
  match order.place with
  | .invalid => 0
  | .behind => 1
  | .covered => 2
  | .join => 3
  | .defer => 4
  | .ready => 5

@[export quorumkit_lean_snapshot_wanted]
def snapshotWanted (order : Capture.Order) : UInt64 := order.wanted.toUInt64

/-- Delay only a due local capture. Add both byte counts and both
clock intervals in naturals before converting a future alarm to C. -/
@[export quorumkit_lean_snapshot_grace]
def snapshotGrace (delay limit first now applied waiting oldest age : UInt64)
    (active known : Bool) (action : UInt8) : UInt64 := Id.run do
  let why : Capture.Trigger ← match action with
    | 9 => pure .entries
    | 10 => pure .bytes
    | _ => return 0
  let limits : Capture.Grace := ⟨delay.toNat, limit.toNat⟩
  let r : Capture.Replay := ⟨active, first.toNat, now.toNat,
    if known then some (applied.toNat + waiting.toNat) else none,
    if age = 0 then none else some (oldest.toNat + age.toNat)⟩
  return ((limits.hold r why).getD 0).toUInt64

@[export quorumkit_lean_append_local]
def appendLocalEntry (state : ReplicaState) (maxIndex : UInt64) : ReplicaState × Bool :=
  match appendLocal state maxIndex with
  | none => (state, false)
  | some next => (next, true)

/-- Match `quorumkit_raft_change_result` in the C header. -/
@[export quorumkit_lean_check_change]
def checkChange (state : ReplicaState) (committed index : UInt64) (busy : Bool)
    (expectedTerm expectedIndex : UInt64) (expectedVoters : Array UInt64) : UInt8 :=
  match Raft.checkChange state committed index busy expectedTerm expectedIndex expectedVoters.toList with
  | .rejected => 0
  | .busy => 1
  | .ready => 2

@[export quorumkit_lean_membership_caught_up_through]
def membershipReady (state : ReplicaState) (barrier : UInt64) (voters peers indexes : Array UInt64) : Bool :=
  -- Each peer and its durable match occupy the same slot in the two arrays.
  let positions := peers.toList.zip indexes.toList
  membershipCaughtUpThrough state barrier voters.toList (fun peer => (positions.lookup peer).map UInt64.toNat)

@[export quorumkit_lean_append_membership]
def appendConfiguration (state : ReplicaState) (committed maxIndex : UInt64) (voters : Array UInt64) :
    ReplicaState × Bool :=
  let change := if voters.isEmpty then MembershipChange.finish else MembershipChange.start voters.toList
  match appendMembership state committed maxIndex change with
  | none => (state, false)
  | some next => (next, true)

@[export quorumkit_lean_membership_committed]
def finishConfiguration (state : ReplicaState) (committed : UInt64) : ReplicaState :=
  membershipCommitted state committed.toNat

/-- A final voter list can reach disk before it commits. Until then
use a log barrier for membership reads. See Ongaro's thesis, §4.3. -/
@[export quorumkit_lean_configuration_stable]
def configurationStable (index committed : UInt64) (joint : Bool) : Bool :=
  !joint && decide (index ≤ committed)

@[export quorumkit_lean_has_leader_quorum]
def hasContacts (state : ReplicaState) (contacts : Array UInt64) : Bool :=
  hasLeaderQuorum state contacts.toList

@[export quorumkit_lean_check_leader_quorum]
def checkContacts (state : ReplicaState) (contacts : Array UInt64) : ReplicaState :=
  checkLeaderQuorum state contacts.toList

-- A missing voter has no confirmed entries.
private def matchedIndex (positions : List (UInt64 × UInt64)) (peer : UInt64) : Nat :=
  ((positions.lookup peer).getD 0).toNat

def commitMatches (peers indexes : Array UInt64) (peer : UInt64) : Nat :=
  matchedIndex (peers.toList.zip indexes.toList) peer

def commitEntries (committed : UInt64) (terms : Array UInt64) : List (Nat × UInt64) :=
  (terms.toList.zipIdx (committed.toNat + 1)).map Prod.swap

/-- Full scan used by the membership proofs. `History.commitWindow_eq`
connects this result to the native search. -/
def commit (state : ReplicaState) (committed : UInt64) (terms peers indexes : Array UInt64) : UInt64 :=
  UInt64.ofNat (commitAsLeader state (commitMatches peers indexes) committed.toNat (commitEntries committed terms))

/-- C checks that the term window fits in the log. The commit index
lies between the old boundary and the end of the window. Converting it
to a machine word preserves the decision. -/
theorem commit_spec (state : ReplicaState) (committed : UInt64) (terms peers indexes : Array UInt64)
    (fits : committed.toNat + terms.size < UInt64.size) :
    let index := (commit state committed terms peers indexes).toNat
    index = commitAsLeader state (commitMatches peers indexes) committed.toNat (commitEntries committed terms) ∧
      committed.toNat ≤ index ∧ index ≤ committed.toNat + terms.size := by
  -- Rebuild the index of each term in the suffix. The first slot follows the committed
  -- prefix.
  let entries := commitEntries committed terms
  let matched := commitMatches peers indexes
  let chosen := commitAsLeader state matched committed.toNat entries
  have lower : committed.toNat ≤ chosen := commitAsLeader_monotone state matched committed.toNat entries
  have upper : chosen ≤ committed.toNat + terms.size := by
    by_cases advanced : committed.toNat < chosen
    · obtain ⟨_, _, member, _⟩ := commitAsLeader_has_certificate state matched committed.toNat entries advanced
      obtain ⟨entry, inLog, same⟩ := List.mem_map.mp member
      have endOfLog := List.snd_lt_of_mem_zipIdx inLog
      have atIndex : entry.2 = chosen := congrArg Prod.fst same
      simp only [Array.length_toList] at endOfLog
      omega
    · omega
  have same : (commit state committed terms peers indexes).toNat = chosen :=
    UInt64.toNat_ofNat_of_lt' (Nat.lt_of_le_of_lt upper fits)
  exact ⟨same, same.symm ▸ lower, same.symm ▸ upper⟩

/-- The host checks the term order and counts the entries from earlier
terms after `committed`. Only the remaining suffix can advance commit.
Build the peer table once for all probes in this decision. -/
@[export quorumkit_lean_commit_window]
def commitWindow (state : ReplicaState) (committed older : UInt64) (peers indexes : Array UInt64) : UInt64 :=
  match activeMembership state with
  | none => committed
  | some membership =>
    let positions := peers.toList.zip indexes.toList
    let lower := committed.toNat + older.toNat
    let tip := quorumTip membership.configuration (matchedIndex positions) lower state.hard.lastLogIndex.toNat

    -- A quorum at the last older entry alone proves nothing about this
    -- term. Leave the whole older prefix pending until a new entry passes.
    if lower < tip then UInt64.ofNat tip else committed

@[export quorumkit_lean_result_state]
def resultState (result : ReplicaState × Bool) : ReplicaState := result.1

@[export quorumkit_lean_result_granted]
def resultGranted (result : ReplicaState × Bool) : Bool := result.2

@[export quorumkit_lean_state_term]
def stateTerm (state : ReplicaState) : UInt64 := state.hard.term

@[export quorumkit_lean_state_has_vote]
def stateHasVote (state : ReplicaState) : Bool := state.hard.votedFor.isSome

@[export quorumkit_lean_state_voted_for]
def stateVotedFor (state : ReplicaState) : UInt64 := state.hard.votedFor.getD 0

@[export quorumkit_lean_state_last_term]
def stateLastTerm (state : ReplicaState) : UInt64 := state.hard.lastLogTerm

@[export quorumkit_lean_state_last_index]
def stateLastIndex (state : ReplicaState) : UInt64 := state.hard.lastLogIndex

@[export quorumkit_lean_state_role]
def stateRole (state : ReplicaState) : UInt8 :=
  match state.role with
  | .follower => 0
  | .candidate .. => 1
  | .leader .. => 2

@[export quorumkit_lean_append_retry_index]
def appendRetry (next matched followerNext conflictNext : UInt64) : UInt64 :=
  UInt64.ofNat (appendRetryIndex next.toNat matched.toNat followerNext.toNat conflictNext.toNat)

/-- The C result represents the same index when the probe is past the
confirmed prefix. The result fits in the input index's machine word. -/
theorem appendRetry_index {next matched : UInt64} (ahead : matched.toNat < next.toNat)
    (followerNext conflictNext : UInt64) :
    (appendRetry next matched followerNext conflictNext).toNat =
      appendRetryIndex next.toNat matched.toNat followerNext.toNat conflictNext.toNat := by
  apply UInt64.toNat_ofNat_of_lt'
  exact Nat.lt_of_le_of_lt (appendRetryIndex_backtracks ahead _ _) (UInt64.toNat_lt next)

@[export quorumkit_lean_append]
def append (state : ReplicaState) (term baseTerm baseIndex committed prevTerm prevIndex leaderCommit : UInt64)
    (localTerms incomingTerms : Array UInt64) : ReplicaState × Option AppendEdit :=
  receiveAppend state term
    { baseIndex := baseIndex.toNat, baseTerm, entries := localTerms.toList, committed := committed.toNat }
    { prevIndex := prevIndex.toNat, prevTerm, entries := incomingTerms.toList, leaderCommit := leaderCommit.toNat }

@[export quorumkit_lean_append_state]
def appendState (result : ReplicaState × Option AppendEdit) : ReplicaState := result.1

@[export quorumkit_lean_append_accepted]
def appendAccepted (result : ReplicaState × Option AppendEdit) : Bool := result.2.isSome

@[export quorumkit_lean_append_keep]
def appendKeep (result : ReplicaState × Option AppendEdit) : UInt64 :=
  (result.2.map fun edit => UInt64.ofNat edit.log.keep).getD 0

@[export quorumkit_lean_append_skip]
def appendSkip (result : ReplicaState × Option AppendEdit) : UInt64 :=
  (result.2.map fun edit => UInt64.ofNat edit.log.skip).getD 0

@[export quorumkit_lean_append_committed]
def appendCommitted (result : ReplicaState × Option AppendEdit) : UInt64 :=
  (result.2.map fun edit => UInt64.ofNat edit.committed).getD 0

end QuorumKit.Raft.Native
