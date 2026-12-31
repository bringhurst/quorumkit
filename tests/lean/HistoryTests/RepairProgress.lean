import QuorumKit.SegmentedLog.History.RepairProgress

/-!
# Which missing service can strand a repair?

Each run reaches a safe state with a missing record. Repeat the given
cycle forever. Every cycle ends at exactly the same five cursors and
credit limits. Every intermediate step also preserves safety.
-/

namespace HistoryTests.RepairProgress
open QuorumKit.SegmentedLog.Stream

private def feed : Feed := ⟨⟨7, 1⟩, [[42, 0, 255]]⟩
private def grant : Window := ⟨1, 3⟩
private def frame := Event.receive feed.id 0 [42, 0, 255]
private def ack := Event.ack feed.id 1 grant
private def play (flow : Flow) (events : List Event) := events.foldl (·.step feed ·) flow
private def initial : Flow := { edge := grant }

private def stalled (before cycle : List Event) (window := grant) : Bool :=
  let flow := play { edge := window } before
  !cycle.isEmpty && flow.committed < feed.records.length && play flow cycle == flow

-- A record cannot fit in the byte grant. A missing scheduler wakeup
-- leaves even the full grant unused. Losing the source strands the frame.
#guard stalled [] [.send, .flush] ⟨1, 2⟩
#guard stalled [] [.flush, .commit 1]
#guard stalled [.send] [.send, .flush]

-- Crash between delivery and each flush, or leave the disk stalled.
#guard stalled [.send] [frame, .restart, .flush]
#guard stalled [.send, frame] [.send, frame, ack]

-- Lose every ACK. Then let ACKs through and stall the metadata group.
#guard stalled [.send, frame, .flush] [.flush, .commit 1]
#guard stalled [.send, frame, .flush, ack] [ack, .flush]
#guard (play initial [.send, frame, .flush, ack, .commit 1]).committed == 1

/-- Safety also covers a partial iteration, including any number of
restarts. No fairness assumption enters this argument. -/
example (window : Window) (events : List Event) : Safe feed (play { edge := window } events) :=
  (start window).replay events

/-- The sender can keep waking up after publication. No new record
fits, so those turns send no packets. Each other service runs once. -/
private def event : Nat → Event
  | 0 => .send
  | 1 => frame
  | 2 => .flush
  | 3 => ack
  | 4 => .commit 1
  | _ => .send

private def state : Nat → Flow
  | 0 => initial
  | t + 1 => (state t).step feed (event t)

private theorem quiet (t : Nat) : state (t + 5) = state 5 := by
  induction t with
  | zero => rfl
  | succ t ih =>
    change (state (t + 5)).step feed .send = state 5
    rw [ih]
    rfl

-- No promise to flush an empty queue or deliver the same frame forever
-- is needed to establish progress on this schedule.
example : Service feed state event := by
  constructor
  · exact start grant
  · intro t
    rfl
  · intro t
    rcases t with _ | _ | _ | _ | _ | t <;> simp [event, frame, ack]
  · intro t i fits _ _
    have zero : i = 0 := Nat.eq_zero_of_le_zero (Nat.le_of_lt_succ fits)
    subst zero
    refine ⟨t, Nat.le_refl _, ?_⟩
    rcases t with _ | _ | _ | _ | _ | t
    all_goals try rw [quiet]
    all_goals decide
  · intro t pending
    rcases t with _ | _ | _ | _ | _ | t
    · exact ⟨0, Nat.le_refl _, rfl⟩
    all_goals try rw [quiet] at pending
    all_goals exact False.elim (Nat.lt_irrefl _ pending)
  · intro t i fits sent next
    have zero : i = 0 := Nat.eq_zero_of_le_zero (Nat.le_of_lt_succ fits)
    subst zero
    rcases t with _ | _ | _ | _ | _ | t
    · exact False.elim ((by decide : ¬ 0 < (state 0).sent) sent)
    · exact ⟨1, Nat.le_refl _, rfl⟩
    all_goals try rw [quiet] at next
    all_goals contradiction
  · intro t pending
    rcases t with _ | _ | _ | _ | _ | t
    all_goals try rw [quiet] at pending
    all_goals first | exact ⟨2, Nat.le_refl _, rfl⟩ | exact False.elim (Nat.lt_irrefl _ pending)
  · intro t pending
    rcases t with _ | _ | _ | _ | _ | t
    all_goals try rw [quiet] at pending
    all_goals first | exact ⟨3, Nat.le_refl _, 1, grant, Nat.le_refl _, Nat.le_refl _, rfl⟩
                    | exact False.elim (Nat.lt_irrefl _ pending)
  · intro t pending
    rcases t with _ | _ | _ | _ | _ | t
    all_goals try rw [quiet] at pending
    all_goals first | exact ⟨4, Nat.le_refl _, 1, Nat.le_refl _, Nat.le_refl _, rfl⟩
                    | exact False.elim (Nat.lt_irrefl _ pending)

end HistoryTests.RepairProgress
