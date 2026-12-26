import QuorumKit.Paxos.History.Agreement

/-!
# When did the first accept leave A?

A sends Steve and loses power. B replays that accept after A restarts.
Look on A's disk first. The owner voted for Steve before broadcasting.
We can trace every later vote back to that write, even if a higher vote
has since replaced it. See Lamport, Paxos Made Simple, §§2.2, 2.5 and 3.
-/

namespace QuorumKit.Paxos.History

/-- A reply carries the whole image. The leader projects the same set of
images onto each slot, including holes before the last reported vote. -/
abbrev Replies (α : Type) := List (Peer × Acceptor α)

inductive Phase (α : Type) where
  | idle
  | waiting (ballot : Ballot)
  | leading (ballot : Ballot) (replies : Replies α)

structure State (α : Type) where
  logs : Peer → Local α := fun _ => {}
  phase : Peer → Phase α := fun _ => .idle

namespace State
variable {α : Type}

/-- A owns 1, 4, 7 in a group of three. A higher promise on disk rules
out using the same number after restart. -/
def owner (group : Configuration) (b : Ballot) : Peer :=
  UInt64.ofNat ((b.toNat - 1) % group.peers.length)

def project (rows : Replies α) (b : Ballot) (s : Slot) : List (Promise α) :=
  rows.map fun (peer, image) => ⟨peer, b, image.accepted s⟩

def Genuine (state : State α) (b : Ballot) (rows : Replies α) : Prop :=
  ∀ row ∈ rows, (b, row.2) ∈ (state.logs row.1).promises

def Issued (state : State α) (group : Configuration) (s : Slot) (v : Vote α) : Prop :=
  (s, v) ∈ (state.logs (owner group v.ballot)).votes

def enter (state : State α) (peer : Peer) (phase : Phase α) : State α :=
  { state with phase := fun p => if p = peer then phase else state.phase p }

def promise (state : State α) (group : Configuration) (peer : Peer) (b : Ballot)
    (disk : Acceptor α) : State α :=
  let old := state.logs peer
  let next := { old with disk, promises := (b, old.disk) :: old.promises }
  let phase := if peer = owner group b then .waiting b else .idle
  { state.enter peer phase with logs := fun p => if p = peer then next else state.logs p }

def vote (state : State α) (peer : Peer) (s : Slot) (v : Vote α) (disk : Acceptor α) : State α :=
  let old := state.logs peer
  let next := { old with disk, votes := (s, v) :: old.votes }
  { state with logs := fun p => if p = peer then next else state.logs p }

end State

open State

/-- One event ends at a successful save or a change of volatile state.
The network can deliver any earlier send, repeatedly or never. A failed
save followed by recovery leaves either the old state or the saved state.
Both can restart without sending a reply. -/
inductive Step {α : Type} [DecidableEq α] (group : Configuration) (state : State α) : State α → Prop where
  | promise (peer : Peer) (b : Ballot) (disk : Acceptor α) (member : peer ∈ group.peers)
      (sent : peer = owner group b ∨ ∃ image, (b, image) ∈ (state.logs (owner group b)).promises)
      (saved : (state.logs peer).disk.prepare b = some disk) :
      Step group state (state.promise group peer b disk)
  | freeze (b : Ballot) (rows : Replies α)
      (waiting : state.phase (owner group b) = .waiting b)
      (distinct : (rows.map Prod.fst).Nodup) (enough : rows.length = group.prepareCount)
      (own : owner group b ∈ rows.map Prod.fst) (delivered : state.Genuine b rows) :
      Step group state (state.enter (owner group b) (.leading b rows))
  | issue (s : Slot) (v : Vote α) (disk : Acceptor α) (rows : Replies α) (fresh : α)
      (positive : 0 < s) (leader : state.phase (owner group v.ballot) = .leading v.ballot rows)
      (selected : propose group v.ballot (project rows v.ballot s) fresh = some v)
      (saved : (state.logs (owner group v.ballot)).disk.accept s v = some disk) :
      Step group state (state.vote (owner group v.ballot) s v disk)
  | accept (peer : Peer) (s : Slot) (v : Vote α) (disk : Acceptor α) (member : peer ∈ group.peers)
      (sent : state.Issued group s v) (saved : (state.logs peer).disk.accept s v = some disk) :
      Step group state (state.vote peer s v disk)
  | restart (peer : Peer) : Step group state (state.enter peer .idle)

/-- Check the fixed configuration once, before the first disk event. -/
inductive Reached {α : Type} [DecidableEq α] (group : Configuration) : State α → Prop where
  | start (valid : group.valid = true) : Reached group {}
  | step {before after} (prior : Reached group before) (event : Step group before after) : Reached group after

variable {α : Type} [DecidableEq α] {group : Configuration} {state next : State α}

namespace Step

/-- Proof records grow even when the peer replaces its latest vote. -/
theorem promises (event : Step group state next) (p : Peer) :
    (state.logs p).promises ⊆ (next.logs p).promises := by
  cases event <;> simp [State.promise, vote, enter] <;> split <;> simp_all

theorem votes (event : Step group state next) (p : Peer) :
    (state.logs p).votes ⊆ (next.logs p).votes := by
  cases event <;> simp [State.promise, vote, enter] <;> split <;> simp_all

theorem genuine (event : Step group state next) {b rows} (old : state.Genuine b rows) :
    next.Genuine b rows := fun row present => event.promises _ (old row present)

end Step

namespace Reached

variable (run : Reached group state)
include run

theorem valid : group.valid = true := by
  induction run with
  | start ok => exact ok
  | step _ _ ih => exact ih

theorem recorded (p : Peer) : Recorded (state.logs p) := by
  induction run with
  | start => exact .empty
  | step prior event ih =>
    cases event with
    | promise peer _ _ _ _ saved =>
      by_cases same : p = peer
      · subst p
        simpa [promise] using Recorded.prepare ih saved
      · simpa [promise, same] using ih
    | issue s v _ _ _ _ _ _ saved =>
      by_cases same : p = owner group v.ballot
      · subst p
        simpa [vote] using Recorded.accept ih saved
      · simpa [vote, same] using ih
    | accept peer _ _ _ _ _ saved =>
      by_cases same : p = peer
      · subst p
        simpa [vote] using Recorded.accept ih saved
      · simpa [vote, same] using ih
    | freeze | restart => exact ih

private theorem member {p b image} (sent : (b, image) ∈ (state.logs p).promises) : p ∈ group.peers := by
  induction run with
  | start => contradiction
  | step prior event ih =>
    cases event with
    | promise peer _ _ inside _ _ =>
      by_cases here : p = peer
      · exact here.symm ▸ inside
      · exact ih (by simpa [promise, here] using sent)
    | issue | accept =>
      apply ih
      simp only [vote] at sent
      split at sent
      · subst p
        exact sent
      · exact sent
    | freeze | restart => exact ih sent

/-- C may receive B's promise long after B has voted again. Check the
image B sent. Each slot still passes the proposer's admission rule. -/
theorem valid_batch {b : Ballot} {rows : Replies α} (positive : b ≠ 0)
    (distinct : (rows.map Prod.fst).Nodup) (sent : state.Genuine b rows) (s : Slot) :
    Promise.validBatch group.peers b (project rows b s) = true := by
  refine valid_batch_iff.mpr ⟨positive, ?_, ?_⟩
  · simpa [project, Function.comp_def] using distinct

  intro reply present
  obtain ⟨⟨p, image⟩, row, rfl⟩ := List.mem_map.mp present
  have promised := sent (p, image) row
  have recorded := run.recorded p
  refine ⟨rfl, run.member promised, ?_⟩

  intro v found
  obtain ⟨saved, lower⟩ := (recorded.report promised).origin s v found
  exact ⟨recorded.nonzero saved, lower⟩

/-- A delayed promise cannot change an active leader's table. A new
prepare has to raise its local promise first. -/
theorem frozen {p b rows} (leader : state.phase p = .leading b rows) : state.Genuine b rows := by
  induction run with
  | start => contradiction
  | step prior event ih =>
    apply event.genuine
    cases event with
    | freeze =>
      simp only [enter] at leader
      split at leader
      · cases leader
        assumption
      · exact ih leader
    | promise =>
      simp only [promise, enter] at leader
      split at leader
      · split at leader <;> contradiction
      · exact ih leader
    | restart =>
      simp only [enter] at leader
      split at leader
      · contradiction
      · exact ih leader
    | issue | accept => exact ih leader

end Reached
end QuorumKit.Paxos.History
