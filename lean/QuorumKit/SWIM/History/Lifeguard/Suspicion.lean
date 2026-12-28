import QuorumKit.SWIM.History.Gossip
import QuorumKit.SWIM.History.Reports
import QuorumKit.SWIM.Lifeguard.Suspicion

/-!
# Can a relay shorten A's wait twice?

A tells B it missed C. D passes the same news to B. Expect one
origin, one copy budget and one alarm measured from the first time
B heard about C.
-/

namespace QuorumKit.SWIM.History.Lifeguard
open QuorumKit.SWIM.Lifeguard Suspicion

variable {book : Suspicion} {c : Claim} {row : View} {now : Nat}

theorem duplicate (known : c ∈ book.entries.map Witness.claim) : book.add c = book := by
  simp only [add, known, true_or, ite_true]

/-- A confirmation can save time only against the same report. -/
theorem shorter (changed : ((book.add c).retime row).grace < (book.retime row).grace) :
    row.report.state = .suspect ∧ c.report = row.report ∧
    c ∉ book.entries.map Witness.claim ∧ (book.about row.report).length ∈ [1, 2] := by
  unfold add at changed
  split at changed
  · exact False.elim (Nat.lt_irrefl _ changed)
  · rename_i fresh
    by_cases suspect : row.report.state = .suspect
    · by_cases same : c.report = row.report
      · refine ⟨suspect, same, fun known => fresh (.inl known), ?_⟩
        simp [retime, about, suspect, same] at changed ⊢
        unfold delay at changed
        repeat' split at changed
        all_goals omega
      · simp [retime, suspect, about, same] at changed
    · simp [retime, suspect] at changed

/-- A confirmation changes only the grace period. Keep the original
observation time even when the new deadline is already in the past. -/
theorem alarm (book : Suspicion) (suspect : row.report.state = .suspect) :
    (book.retime row).alarm = some ⟨row.observer, row.report.subject, row.report.incarnation,
      row.observedAt + delay (book.about row.report).length⟩ ∧
    20 ≤ (book.retime row).grace ∧ (book.retime row).grace ≤ 40 := by
  simp [retime, suspect, View.alarm, delay]
  split <;> first | decide | split <;> decide

theorem immediate {token : Alarm} : book.early now row = some token ↔
    (book.retime row).grace < row.grace ∧ (book.retime row).expire now token ≠ book.retime row := by
  simp [early, guard, Option.bind_eq_some_iff, expires, View.alarm]

  constructor
  · rintro ⟨⟨state, rfl⟩, shorter, due⟩
    exact ⟨shorter, state, rfl, due⟩
  · rintro ⟨shorter, state, rfl, due⟩
    exact ⟨⟨state, rfl⟩, shorter, due⟩

/-- Throw away the witnesses for an older incarnation as soon as the
row changes. A delayed miss must still match the current row. -/
theorem current_report (d : Detector) (w : Witness) :
    w ∈ (book.current d).entries ↔ w ∈ book.entries ∧ ∃ v ∈ d.rows, v.report = w.claim.report := by
  simp [current]

/-- Every outgoing claim names a witness with a send left. The witness
comes from the candidate SWIM chose for that subject. -/
theorem sent_claim {g : Gossip} {room : Nat} {packet : Packet}
    (sent : c ∈ (book.attach g room packet).2.2.2) :
    c.report ∈ (book.attach g room packet).2.2.1.reports ∧
    ∃ w ∈ book.entries, w.claim = c ∧ w.sent < g.copies := by
  obtain ⟨report, chosen, picked⟩ := List.mem_filterMap.mp sent
  obtain ⟨w, first, rfl⟩ := Option.map_eq_some_iff.mp picked

  have fromBook := List.mem_of_mem_head? (l := (book.about report).mergeSort
    (fun a b => a.sent ≤ b.sent)) (a := w) first
  simp [about] at fromBook
  obtain ⟨member, same⟩ := fromBook

  refine ⟨same ▸ chosen, w, member, rfl, ?_⟩
  obtain ⟨item, was, eq, budget⟩ := attached_report chosen
  obtain ⟨before, _, rfl⟩ := List.mem_map.mp was

  cases pick : book.pick before.report with
  | none =>
    simp [candidate, pick] at eq
    rw [← eq, pick] at first
    contradiction
  | some e =>
    simp [candidate, pick] at eq budget
    rw [← eq, pick] at first
    exact Option.some.inj first ▸ budget

/-- Count one send per packet for each origin. This includes packets
that the network drops after the detector hands them to the host. -/
theorem spent (g : Gossip) (room : Nat) (packets : List Packet) {w : Witness}
    (was : w ∈ book.entries) :
    let (after, _, sent) := book.pack g room packets
    { w with sent := w.sent + sent.countP (fun item => w.claim ∈ item.2) } ∈ after.entries := by
  induction packets generalizing book g w with
  | nil => simpa [pack] using was
  | cons packet rest ih =>
    let first := book.attach g room packet
    let batch := first.2.2.2
    let charged := if w.claim ∈ batch then { w with sent := w.sent + 1 } else w
    have member : charged ∈ first.1.entries := by
      change charged ∈ (book.charge batch).entries
      unfold charge
      exact List.mem_map.mpr ⟨w, was, rfl⟩

    have more := ih first.2.1 member
    let later := first.1.pack first.2.1 room rest
    let sent := first.2.2 :: later.2.2
    change { w with sent := w.sent + sent.countP (fun item => w.claim ∈ item.2) } ∈ later.1.entries
    by_cases included : w.claim ∈ first.2.2.2 <;>
      simpa [sent, later, List.countP_cons, charged, batch, included, Nat.add_assoc,
        Nat.add_comm, Nat.add_left_comm] using more

/-- Track the origins through a whole step, including sends to several
helpers. Sending changes the counts and keeps the list of names. -/
structure Counted (book : Suspicion) : Prop where
  distinct : (book.entries.map Witness.claim).Nodup
  limit : ∀ r, (book.about r).length ≤ 3

/-- For one incarnation of one suspect the witnesses name different
observers, even after several rounds of gossip. -/
theorem Counted.origins (ok : Counted book) (r : Report) :
    ((book.about r).map (·.claim.source)).Nodup := by
  have unique : ((book.about r).map Witness.claim).Nodup :=
    ok.distinct.sublist (List.filter_sublist.map _)

  rw [List.nodup_iff_pairwise_ne, List.pairwise_map] at unique ⊢
  apply unique.imp_of_mem
  intro a b ha hb different same
  have sameReport : a.claim.report = b.claim.report :=
    (eq_of_beq (List.mem_filter.mp ha).2).trans (eq_of_beq (List.mem_filter.mp hb).2).symm

  apply different
  exact Claim.mk.injEq .. |>.mpr ⟨sameReport, same⟩

theorem empty : Counted {} := by
  constructor <;> simp [about]

private theorem Counted.added (ok : Counted book) (c : Claim) : Counted (book.add c) := by
  unfold add
  split
  · exact ok
  · rename_i fresh
    have newName : c ∉ book.entries.map Witness.claim := fun known => fresh (.inl known)
    have room : (book.about c.report).length < 3 := Nat.lt_of_not_ge fun full => fresh (.inr full)

    constructor
    · simp only [List.map_append, List.map_cons, List.map_nil, List.nodup_append]
      refine ⟨ok.distinct, by simp, ?_⟩
      intro a ha b hb
      obtain rfl := List.mem_singleton.mp hb
      exact fun eq => newName (eq ▸ ha)
    · intro r
      by_cases same : c.report = r
      · subst r
        simpa [about] using Nat.le_of_lt_succ room
      · simpa [about, same] using ok.limit r

private theorem Counted.learned (ok : Counted book) (input : Detector.Input) (claims : List Claim) :
    Counted (book.learn input claims) := by
  have heard : Counted (claims.foldl add book) := by
    induction claims generalizing book with
    | nil => exact ok
    | cons claim rest ih => exact ih (ok.added claim)

  unfold learn
  split
  · exact heard.added _
  · exact heard

private theorem Counted.kept (ok : Counted book) (d : Detector) : Counted (book.current d) := by
  refine ⟨ok.distinct.sublist (List.filter_sublist.map _), ?_⟩
  intro r
  exact Nat.le_trans (List.filter_sublist.filter _).length_le (ok.limit r)

private theorem Counted.charged (ok : Counted book) (batch : List Claim) :
    Counted (book.charge batch) := by
  have same (w : Witness) :
      (if w.claim ∈ batch then { w with sent := w.sent + 1 } else w).claim = w.claim := by
    split <;> rfl

  constructor
  · simpa only [charge, List.map_map, Function.comp_def, same] using ok.distinct
  · intro r
    simpa only [charge, about, List.filter_map, List.length_map, Function.comp_def, same]
      using ok.limit r

private theorem Counted.packed (ok : Counted book) (g : Gossip) (room : Nat)
    (packets : List Packet) : Counted (book.pack g room packets).1 := by
  induction packets generalizing book g with
  | nil => exact ok
  | cons packet rest ih => exact ih (ok.charged _) _

/-- Every suspicion on an accepted packet has an origin. Check the
order too, so two reports on one packet cannot trade origins. -/
theorem tagged {d : Detector} {sender : Node} {data : Datagram} {claims : List Claim}
    {out : Effects} (run : book.step d now (.receive sender data) claims = some out) :
    claims.map Claim.report = data.reports.filter (·.state == .suspect) ∧
    ∀ entry ∈ claims, entry.source ≠ entry.report.subject ∧
      (entry.source = d.peer.localId ∨ (d.view entry.source).isSome) := by
  simp [Suspicion.step, guard, Option.bind_eq_some_iff] at run
  obtain ⟨input, prepared, accepted, _⟩ := run
  simp [Detector.prepare, guard, Option.bind_eq_some_iff] at prepared
  obtain ⟨_, _, rfl⟩ := prepared

  simpa [valid] using accepted

theorem Counted.step {d : Detector} {event : Event} {claims : List Claim} {out : Effects}
    (ok : Counted book) (run : book.step d now event claims = some out) : Counted out.book := by
  simp [Suspicion.step, guard, Option.bind_eq_some_iff] at run
  obtain ⟨input, _, _, _, _, _, rfl⟩ := run
  exact (((ok.learned input claims).kept _).kept _).packed _ _ _

end QuorumKit.SWIM.History.Lifeguard
