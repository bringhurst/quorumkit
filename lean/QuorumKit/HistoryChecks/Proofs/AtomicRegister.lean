import QuorumKit.HistoryChecks.AtomicRegister
import QuorumKit.Specification.AtomicRegister

/-!
# Where did Bob's answer come from?

After each step, keep the last write and its place in the order.
Every earlier write comes before it. This gives `ReadsFrom` in both
directions. A legal read has only one possible answer at this step.
-/

namespace QuorumKit.HistoryChecks.AtomicRegister
open Specification.AtomicRegister

variable {Value : Type} {calls : List (Record Value)} {order : List Nat} {initial value : Value}

def decode (record : Record Value) : Call Value :=
  ⟨record.session, record.start, match record.op with
    | .write written time => .write written time
    | .read reply => .read reply⟩

@[simp] theorem finish (record : Record Value) : (decode record).finish = record.finish := by
  cases record with | mk _ _ op => cases op <;> rfl

private theorem ended (first second : Record Value) :
    first.endedBefore second.start ↔ (decode first).Precedes (decode second) := by
  simp [Record.endedBefore, Option.any_eq_true, Call.Precedes,
    show (decode second).start = second.start from rfl]

theorem input : wellFormed calls ↔ WellFormed (calls.map decode) := by
  simp only [wellFormed, Bool.and_eq_true, decide_eq_true_eq, List.all_eq_true,
    Bool.or_eq_true, bne_iff_ne, ended, Option.all_eq_true]
  have starts : (calls.map decode).map Call.start = calls.map Record.start := by
    rw [List.map_map]
    rfl

  constructor
  · rintro ⟨unique, valid⟩
    refine ⟨starts ▸ unique, ?_, ?_⟩
    · simp only [List.forall_mem_map, finish]
      exact fun first firstSeen time replied => (valid first firstSeen).1 time replied
    · simp only [List.forall_mem_map]
      intro first firstSeen second secondSeen same startsEarlier
      exact ((valid first firstSeen).2 second secondSeen).resolve_left fun bad =>
        bad.elim (· same) (Nat.not_le_of_lt startsEarlier)
  · intro formed
    refine ⟨starts ▸ formed.starts, fun first firstSeen => ⟨?_, fun second secondSeen => ?_⟩⟩
    · intro time replied
      exact formed.intervals (decode first) (List.mem_map_of_mem firstSeen) time (by rwa [finish])
    · by_cases same : first.session = second.session
      · by_cases startsEarlier : first.start < second.start
        · exact Or.inr (formed.serial _ (List.mem_map_of_mem firstSeen)
            _ (List.mem_map_of_mem secondSeen) same startsEarlier)
        · exact Or.inl (Or.inr (Nat.le_of_not_lt startsEarlier))
      · exact Or.inl (Or.inl same)

private def keep (calls : List (Record Value)) (order : List Nat) (op : Call Value) : Prop :=
  op ∈ calls.map decode ∧ op.start ∈ order

private def before (order : List Nat) (first second : Call Value) : Prop :=
  order.idxOf first.start < order.idxOf second.start

-- Stop just before the next call. A read here must see the initial value
-- or the last write in the part of the order we have already replayed.
private def Current (initial : Value) (calls : List (Record Value)) (order : List Nat)
    (cursor : Nat) (value : Value) : Prop :=
  (value = initial ∧ ∀ writer, keep calls order writer → (∃ written, writer.Writes written) →
    ¬ order.idxOf writer.start < cursor) ∨
  ∃ writer, keep calls order writer ∧ writer.Writes value ∧ order.idxOf writer.start < cursor ∧
    ∀ other, keep calls order other → (∃ written, other.Writes written) → order.idxOf other.start < cursor →
      other = writer ∨ before order other writer

private theorem unique {cursor : Nat} {other : Value} (first : Current initial calls order cursor value)
    (second : Current initial calls order cursor other) : value = other := by
  rcases first with ⟨rfl, none⟩ | ⟨left, leftKept, leftWrote, leftBefore, last⟩ <;>
    rcases second with ⟨rfl, empty⟩ | ⟨right, rightKept, rightWrote, rightBefore, final⟩
  · rfl
  · exact False.elim (none right rightKept ⟨_, rightWrote⟩ rightBefore)
  · exact False.elim (empty left leftKept ⟨_, leftWrote⟩ leftBefore)
  · have same : left = right := by
      rcases final left leftKept ⟨_, leftWrote⟩ leftBefore with sameWriter | earlier
      · exact sameWriter
      rcases last right rightKept ⟨_, rightWrote⟩ rightBefore with sameWriter | later
      · exact sameWriter.symm
      exact False.elim (Nat.lt_asymm earlier later)

    subst right
    obtain ⟨_, leftWrite⟩ := leftWrote
    obtain ⟨_, rightWrite⟩ := rightWrote
    exact (Access.write.inj (leftWrite.symm.trans rightWrite)).1

private theorem same_place (formed : WellFormed (calls.map decode)) {first second : Call Value}
    (firstKept : keep calls order first) (secondKept : keep calls order second)
    (sameIndex : order.idxOf first.start = order.idxOf second.start) : first = second := by
  apply formed.eq_of_same_start firstKept.1 secondKept.1
  have left := List.getElem?_eq_getElem (List.idxOf_lt_length_of_mem firstKept.2)
  have right := List.getElem?_eq_getElem (List.idxOf_lt_length_of_mem secondKept.2)
  rw [List.getElem_idxOf, sameIndex] at left
  rw [List.getElem_idxOf] at right
  exact Option.some.inj (left.symm.trans right)

private theorem advance {cursor : Nat} (formed : WellFormed (calls.map decode))
    (now : Current initial calls order cursor value) {call : Call Value} (kept : keep calls order call)
    (position : order.idxOf call.start = cursor) (next : Value)
    (write : call.Writes next ∨ (¬ (∃ written, call.Writes written) ∧ next = value)) :
    Current initial calls order (cursor + 1) next := by
  have prior : ∀ priorCall, keep calls order priorCall → order.idxOf priorCall.start < cursor + 1 →
      priorCall = call ∨ order.idxOf priorCall.start < cursor := by
    intro priorCall priorKept earlierIndex
    by_cases earlier : order.idxOf priorCall.start < cursor
    · exact Or.inr earlier
    · exact Or.inl (same_place formed priorKept kept (by omega))

  rcases write with wrote | ⟨read, rfl⟩
  · refine Or.inr ⟨call, kept, wrote, by omega, ?_⟩
    intro priorCall priorKept _ earlierIndex
    simpa only [before, position] using prior priorCall priorKept earlierIndex

  -- Stepping over a read leaves the set of earlier writes alone.
  have earlier : ∀ other, keep calls order other → (∃ written, other.Writes written) →
      order.idxOf other.start < cursor + 1 → order.idxOf other.start < cursor := by
    intro other member wrote index
    exact (prior other member index).resolve_left fun equal => read (equal ▸ wrote)

  rcases now with ⟨equal, empty⟩ | ⟨writer, writerKept, wrote, earlierIndex, last⟩
  · refine Or.inl ⟨equal, ?_⟩
    intro other member write index
    exact empty other member write (earlier other member write index)
  · refine Or.inr ⟨writer, writerKept, wrote, by omega, ?_⟩
    intro other member write index
    exact last other member write (earlier other member write index)

private def Step (initial : Value) (calls : List (Record Value)) (order : List Nat)
    (cursor start : Nat) : Prop :=
  ∃ record, calls.find? (·.start == start) = some record ∧ order.idxOf start = cursor ∧
    (∀ prior ∈ calls, prior.endedBefore start → order.idxOf prior.start < cursor) ∧
    match record.op with
    | .read none => False
    | .read (some (_, written)) => Current initial calls order cursor written
    | .write .. => True

private def Steps (initial : Value) (calls : List (Record Value)) (order : List Nat)
    (cursor : Nat) (rest : List Nat) : Prop :=
  ∀ index (fits : index < rest.length), Step initial calls order (cursor + index) rest[index]

private theorem steps_cons {cursor start : Nat} {rest : List Nat} :
    Steps initial calls order cursor (start :: rest) ↔
      Step initial calls order cursor start ∧ Steps initial calls order (cursor + 1) rest := by
  constructor
  · intro steps
    refine ⟨steps 0 (by simp), fun index fits => ?_⟩
    have next := steps (index + 1) (by simpa)
    rw [List.getElem_cons_succ] at next
    simpa [Nat.add_assoc, Nat.add_comm 1] using next
  · rintro ⟨first, rest⟩ (_ | index) fits
    · exact first
    · simpa [Nat.add_assoc, Nat.add_comm 1] using rest index (by simpa using fits)

private theorem replay_iff [DecidableEq Value] (formed : WellFormed (calls.map decode))
    {rest : List Nat} {cursor : Nat} (subset : rest ⊆ order) (now : Current initial calls order cursor value) :
    replay calls order value cursor rest = none ↔ Steps initial calls order cursor rest := by
  induction rest generalizing cursor value with
  | nil => simp [replay, Steps]
  | cons start tail replayTail =>
    rw [steps_cons, replay]
    cases found : calls.find? (·.start == start) with
    | none => simp [Step, found]
    | some record =>
      have named : record.start = start := by simpa using List.find?_some found
      subst start
      have kept : keep calls order (decode record) :=
        ⟨List.mem_map_of_mem (List.mem_of_find?_eq_some found), subset (by simp [decode])⟩
      have later {current} := @replayTail current (cursor + 1) (List.cons_subset.mp subset).2

      conv =>
        rhs
        simp [Step, found]

      by_cases position : order.idxOf record.start = cursor
      case neg => simp [position]
      simp only [position, ne_eq, not_true_eq_false, ite_false, true_and]

      -- A completed predecessor missing from the order has index order.length.
      let late := fun prior : Record Value =>
        prior.endedBefore record.start && cursor ≤ order.idxOf prior.start
      have ready : calls.any late = false ↔
          ∀ prior ∈ calls, prior.endedBefore record.start → order.idxOf prior.start < cursor := by
        simp [late, List.any_eq_false]

      rw [← ready]
      cases calls.any late with
      | true => simp
      | false =>
        simp only [Bool.false_eq_true, ite_false, true_and]
        cases operation : record.op with
        | write next time =>
          have wrote : (decode record).Writes next := ⟨time, by simp [decode, operation]⟩
          simpa using later (advance formed now kept position next (.inl wrote))
        | read reply =>
          cases reply with
          | none => simp
          | some pair =>
            have unchanged := advance formed now kept position value
              (.inr ⟨by simp [Call.Writes, decode, operation], rfl⟩)
            by_cases same : pair.2 = value
            · simp [same, now, later unchanged]
            · have bad : ¬ Current initial calls order cursor pair.2 :=
                fun explained => same (unique explained now)
              simp [same, bad]

/-- The proposed order must describe the very account used in the proof.
A different account may still work when this one fails. -/
def ValidOrder (initial : Value) (calls : List (Record Value)) (order : List Nat) : Prop :=
  WellFormed (calls.map decode) ∧ order.Nodup ∧ (∀ start ∈ order, start ∈ calls.map Record.start) ∧
    ∃ account : Account initial (calls.map decode),
      account.keep = keep calls order ∧ account.before = before order

private def Complete (calls : List (Record Value)) (order : List Nat) : Prop :=
  ∀ record ∈ calls, record.finish.isSome → record.start ∈ order

private theorem check_steps [DecidableEq Value] :
    check initial calls order = none ↔ WellFormed (calls.map decode) ∧
      Steps initial calls order 0 order ∧ Complete calls order := by
  unfold check
  split
  next valid =>
    have formed := input.mp valid
    have start : Current initial calls order 0 initial := Or.inl ⟨rfl, by simp⟩
    rw [← replay_iff formed (List.Subset.refl order) start]
    cases replay calls order initial 0 order <;> simp [formed, List.find?_eq_none, Complete]
  next invalid => simp [← input, invalid]

private theorem at_start (steps : Steps initial calls order 0 order) {start : Nat}
    (member : start ∈ order) : Step initial calls order (order.idxOf start) start := by
  have step := steps _ (List.idxOf_lt_length_of_mem member)
  rwa [Nat.zero_add, List.getElem_idxOf] at step

-- Decode once. The lookup and the account must name the same call.
private theorem at_call (formed : WellFormed (calls.map decode))
    (steps : Steps initial calls order 0 order) {call : Call Value} (kept : keep calls order call) :
    (∀ earlier ∈ calls.map decode, earlier.Precedes call → before order earlier call) ∧
    (call.finish = none → ∃ written, call.Writes written) ∧
    ∀ time answer, call.access = .read (some (time, answer)) →
      ReadsFrom initial (keep calls order) (before order) call answer := by
  obtain ⟨record, found, _, prior, effect⟩ := at_start steps kept.2
  have equal : call = decode record := formed.eq_of_same_start kept.1
    (List.mem_map_of_mem (List.mem_of_find?_eq_some found)) (by
      have named : record.start = call.start := by simpa using List.find?_some found
      exact named.symm)
  subst call

  refine ⟨?_, ?_⟩
  · simp only [List.forall_mem_map]
    exact fun earlier member precedes => prior earlier member ((ended earlier record).mpr precedes)

  cases operation : record.op with
  | write next reply => simp [Call.Writes, decode, operation]
  | read reply =>
    cases reply with
    | none => simp [operation] at effect
    | some pair =>
      obtain ⟨time, answer⟩ := pair
      simp only [operation] at effect
      refine ⟨by simp [Record.finish, operation], ?_⟩
      intro observedTime observedValue read
      have equal : answer = observedValue := by
        simp [decode, operation] at read
        exact read.2
      subst observedValue
      exact effect

private theorem account_of_steps (formed : WellFormed (calls.map decode))
    (steps : Steps initial calls order 0 order) (complete : Complete calls order) :
    ValidOrder initial calls order := by
  have position : ∀ index (fits : index < order.length), order.idxOf order[index] = index := by
    intro index fits
    obtain ⟨_, _, place, _⟩ := steps index fits
    simpa using place

  have includeDone : ∀ call ∈ calls.map decode, call.finish.isSome → keep calls order call := by
    intro call member done
    refine ⟨member, ?_⟩
    obtain ⟨record, seen, rfl⟩ := List.mem_map.mp member
    exact complete record seen (by rwa [finish] at done)

  refine ⟨formed, ?_, ?_, ?_⟩
  · apply List.nodup_iff_eq_of_getElem_eq.mpr
    intro first second firstFits secondFits same
    exact (position first firstFits).symm.trans
      ((congrArg order.idxOf same).trans (position second secondFits))
  · intro start member
    obtain ⟨record, found, _⟩ := at_start steps member
    exact List.mem_map.mpr ⟨record, List.mem_of_find?_eq_some found, by simpa using List.find?_some found⟩

  refine ⟨{
    keep := keep calls order
    before := before order
    included := fun _ kept => kept.1
    complete := includeDone
    pending := fun _ kept => (at_call formed steps kept).2.1
    strict := fun _ => Nat.lt_irrefl _
    transitive := Nat.lt_trans
    total := ?_
    realTime := fun earlier kept _ later => (at_call formed steps later).1 earlier kept.1
    reads := ?_
  }, rfl, rfl⟩
  · intro first kept second also distinct
    have different : order.idxOf first.start ≠ order.idxOf second.start :=
      fun same => distinct (same_place formed kept also same)
    unfold before
    omega
  · intro reader member time answer read
    have kept := includeDone reader member (by simp [Call.finish, read])
    exact (at_call formed steps kept).2.2 time answer read

-- A legal account explains each step with the same last write as replay.
private theorem steps_of_account (valid : ValidOrder initial calls order) :
    Steps initial calls order 0 order ∧ Complete calls order := by
  obtain ⟨_, distinct, known, account, membership, earlier⟩ := valid
  constructor
  · intro index fits
    have member := List.getElem_mem fits
    have lookup : ∃ record, calls.find? (·.start == order[index]) = some record := by
      cases found : calls.find? (·.start == order[index]) with
      | some record => exact ⟨record, rfl⟩
      | none =>
        obtain ⟨record, recorded, same⟩ := List.mem_map.mp (known _ member)
        exact absurd (List.find?_eq_none.mp found record recorded) (by simp [same])

    obtain ⟨record, found⟩ := lookup
    have start : (decode record).start = order[index] := by
      change record.start = order[index]
      simpa using List.find?_some found
    have recorded := List.mem_map_of_mem (f := decode) (List.mem_of_find?_eq_some found)
    have kept : account.keep (decode record) := membership.symm ▸
      (show keep calls order (decode record) from ⟨recorded, start.symm ▸ member⟩)
    have position : order.idxOf (decode record).start = 0 + index := by
      rw [start, distinct.idxOf_getElem, Nat.zero_add]

    refine ⟨record, found, by rw [← start, position], ?_, ?_⟩
    · intro prior seen endedBefore
      rw [← start] at endedBefore
      have precedes := (ended prior record).mp endedBefore
      obtain ⟨time, done, _⟩ := precedes
      have completed := account.complete _ (List.mem_map_of_mem seen) (by simp [done])
      have ordered := account.realTime _ completed _ kept ((ended prior record).mp endedBefore)
      rw [earlier] at ordered
      rw [← position]
      exact ordered

    cases operation : record.op with
    | write => trivial
    | read reply =>
      cases reply with
      | none =>
        have wrote := account.pending _ kept (by simp [Record.finish, operation])
        simp [Call.Writes, decode, operation] at wrote
      | some pair =>
        have read := account.reads _ recorded pair.1 pair.2 (by simp [decode, operation])
        rw [membership, earlier] at read
        rw [← position]
        exact read
  · intro record member done
    have kept := account.complete (decode record) (List.mem_map_of_mem member) (by rwa [finish])
    rw [membership] at kept
    exact kept.2

/-- This equivalence concerns one order. Search stays with the caller. -/
theorem check_iff [DecidableEq Value] :
    check initial calls order = none ↔ ValidOrder initial calls order := by
  rw [check_steps]
  exact ⟨fun ⟨formed, steps, complete⟩ => account_of_steps formed steps complete,
    fun valid => ⟨valid.1, steps_of_account valid⟩⟩

theorem linearizable [DecidableEq Value] (passed : check initial calls order = none) :
    Linearizable initial (calls.map decode) := by
  obtain ⟨formed, _, _, account, _, _⟩ := check_iff.mp passed
  exact ⟨formed, ⟨account⟩⟩

end QuorumKit.HistoryChecks.AtomicRegister
