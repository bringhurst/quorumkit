import QuorumKit.SWIM.Gossip

/-!
# Can an old suspicion buy another send?

B sends two copies of the rumor about C, hears a refutation, then
hears the rumor again. Count every outgoing copy, even one lost on
the way to C. The old rumor has used both tries for good.
-/

namespace QuorumKit.SWIM.History
open Gossip

section
variable {g : Gossip} {packet : Packet} {room : Nat}

/-- Gossip leaves the destination and probe message alone. Use all the
available slots up to the number of reports with tries left. -/
theorem attached (g : Gossip) (room : Nat) (packet : Packet) :
    (g.attach room packet).2.packet = packet ∧
    (g.attach room packet).2.reports = (g.pending.take room).map Entry.report ∧
    (g.attach room packet).2.reports.length = min room g.pending.length := by
  simp [Gossip.attach]

/-- If D had to wait, every report that went out had at most as many
previous sends as D. -/
theorem priority {a b : Entry} (chosen : a ∈ g.pending.take room)
    (waiting : b ∈ g.pending.drop room) : a.sent ≤ b.sent := by
  have sorted : g.pending.Pairwise (fun x y => x.sent ≤ y.sent) := by
    unfold Gossip.pending
    apply List.Pairwise.imp (fun h => of_decide_eq_true h)
    apply List.pairwise_mergeSort
    · simp only [decide_eq_true_eq]
      exact fun _ _ _ => Nat.le_trans
    · simp only [Bool.or_eq_true, decide_eq_true_eq]
      exact fun x y => Nat.le_total x.sent y.sent

  rw [← List.take_append_drop room g.pending] at sorted
  exact (List.pairwise_append.mp sorted).2.2 a chosen b waiting

/-- Every report on the packet came from a current entry with a try left. -/
theorem attached_report {r : Report} (chosen : r ∈ (g.attach room packet).2.reports) :
    ∃ item ∈ g.entries, item.report = r ∧ item.sent < g.copies := by
  obtain ⟨item, took, rfl⟩ := List.mem_map.mp chosen
  have ready := List.mem_of_mem_take took
  simp [Gossip.pending] at ready
  exact ⟨item, ready.1, rfl, ready.2⟩

end

/-- Record reports in the order they left this sender. The host may
change the space available on each packet. -/
inductive Spread (copies : Nat) : Gossip → List Report → Prop where
  | start : Spread copies { copies } []
  | record {g sent} (prior : Spread copies g sent) (news : Report) :
      Spread copies (g.record news) sent
  | send {g sent} (prior : Spread copies g sent) (room : Nat) (packet : Packet) :
      Spread copies (g.attach room packet).1 (sent ++ (g.attach room packet).2.reports)

variable {g : Gossip} {copies : Nat} {sent : List Report}

private def subject (item : Entry) := item.report.subject

private theorem charged (batch : List Report) (item : Entry) :
    (Entry.charge batch item).report = item.report := by
  unfold Entry.charge
  split <;> rfl

theorem Spread.unique (run : Spread copies g sent) :
    (g.entries.map (fun item => item.report.subject)).Nodup := by
  change (g.entries.map subject).Nodup
  induction run with
  | start => simp
  | record prior news ih =>
    unfold Gossip.record
    split
    · exact ih
    · simp only [List.map_append, List.nodup_append, List.map_cons, List.map_nil]
      refine ⟨ih.sublist (List.filter_sublist.map subject), by simp, ?_⟩
      intro a ha b hb
      obtain ⟨item, member, rfl⟩ := List.mem_map.mp ha
      obtain rfl := List.mem_singleton.mp hb
      exact bne_iff_ne.mp (List.mem_filter.mp member).2
  | send prior room packet ih =>
    simp only [Gossip.attach, List.map_map, Function.comp_def, subject, charged]
    exact ih

/-- Count every identity the host still accepts, including departed
nodes. Even after many replacements each one costs at most one row. -/
theorem Spread.space (run : Spread copies g sent) (members : List Node)
    (known : ∀ item ∈ g.entries, item.report.subject ∈ members) :
    g.entries.length ≤ members.length := by
  have subset : g.entries.map subject ⊆ members := by
    intro node mem
    obtain ⟨item, was, rfl⟩ := List.mem_map.mp mem
    exact known item was

  simpa using run.unique.length_le_of_subset subset

/-- Two reports for the same subject cannot share a packet. -/
theorem Spread.distinct (run : Spread copies g sent) (room : Nat) (packet : Packet) :
    ((g.attach room packet).2.reports.map Report.subject).Nodup := by
  simp only [Gossip.attach, List.map_map]
  change ((g.pending.take room).map subject).Nodup
  apply List.Nodup.sublist ((List.take_sublist room g.pending).map subject)
  unfold Gossip.pending
  apply ((List.mergeSort_perm _ _).map subject).symm.nodup
  exact run.unique.sublist (List.filter_sublist.map subject)

-- Keep the exact count for each current report. Every older send
-- has a witness in the table that rules out starting it over at zero.
private structure Counts (g : Gossip) (sent : List Report) : Prop where
  current : ∀ item ∈ g.entries, sent.count item.report = item.sent
  prior : ∀ r ∈ sent, ∃ item ∈ g.entries,
    item.report.subject = r.subject ∧ ¬r.supersedes item.report
  limit : ∀ r, sent.count r ≤ g.copies

private theorem Counts.record (ok : Counts g sent) (news : Report) :
    Counts (g.record news) sent := by
  unfold Gossip.record
  split
  · exact ok

  rename_i fresh
  refine ⟨?_, ?_, ok.limit⟩
  · intro item mem
    simp only [List.mem_append, List.mem_singleton] at mem
    rcases mem with kept | rfl
    · exact ok.current item (List.mem_filter.mp kept).1
    · exact List.count_eq_zero_of_not_mem (fun old => fresh (ok.prior news old))
  · intro r old
    obtain ⟨item, mem, same, stale⟩ := ok.prior r old
    by_cases replaced : item.report.subject = news.subject
    · have stronger : news.supersedes item.report :=
        Decidable.byContradiction fun weaker => fresh ⟨item, mem, replaced, weaker⟩

      refine ⟨⟨news, 0⟩, by simp, replaced.symm.trans same, ?_⟩
      simp only [Report.supersedes, decide_eq_true_eq, ← same, ← replaced, true_and]
        at stronger stale ⊢
      omega
    · exact ⟨item, List.mem_append_left _ (List.mem_filter.mpr ⟨mem, bne_iff_ne.mpr replaced⟩),
        same, stale⟩

private theorem Counts.send (ok : Counts g sent) (run : Spread copies g sent)
    (room : Nat) (packet : Packet) :
    Counts (g.attach room packet).1 (sent ++ (g.attach room packet).2.reports) := by
  let batch := (g.attach room packet).2.reports
  have once : batch.Nodup := by
    have distinct := List.nodup_iff_pairwise_ne.mp (run.distinct room packet)
    have different := List.pairwise_map.mp distinct
    exact different.imp (fun h eq => h (congrArg Report.subject eq))

  constructor
  · intro item mem
    obtain ⟨before, was, rfl⟩ := List.mem_map.mp mem
    change (sent ++ batch).count (Entry.charge batch before).report =
      (Entry.charge batch before).sent
    rw [charged, List.count_append, ok.current before was, once.count]
    by_cases included : before.report ∈ batch <;> simp [Entry.charge, included]
  · intro r old
    rcases List.mem_append.mp old with earlier | current
    · obtain ⟨item, mem, same, stale⟩ := ok.prior r earlier
      refine ⟨Entry.charge batch item, List.mem_map.mpr ⟨item, mem, rfl⟩, ?_⟩
      rw [charged]
      exact ⟨same, stale⟩
    · obtain ⟨item, mem, rfl, _⟩ := attached_report current
      exact ⟨Entry.charge batch item, List.mem_map.mpr ⟨item, mem, rfl⟩,
        by rw [charged], by simp [charged, Report.supersedes]⟩
  · intro r
    change (sent ++ batch).count r ≤ g.copies
    rw [List.count_append, once.count]
    split
    · rename_i chosen
      obtain ⟨item, mem, rfl, budget⟩ := attached_report chosen
      rw [ok.current item mem]
      exact budget
    · simpa using ok.limit r

/-- This counts packets at one sender, across every replacement and
replay. It makes no claim that any particular copy arrived. -/
theorem Spread.copies_sent (run : Spread copies g sent) (r : Report) :
    sent.count r ≤ copies := by
  have saved : Counts g sent ∧ g.copies = copies := by
    induction run with
    | start => exact ⟨by constructor <;> simp, rfl⟩
    | record prior news ih =>
      refine ⟨ih.1.record news, ?_⟩
      unfold Gossip.record
      split <;> exact ih.2
    | send prior room packet ih => exact ⟨ih.1.send prior room packet, ih.2⟩

  rw [← saved.2]
  exact saved.1.limit r

end QuorumKit.SWIM.History
