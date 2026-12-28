import QuorumKit.SegmentedLog.Inventory
import QuorumKit.SegmentedLog.History.Directory

/-!
# What backs the receipt after A goes away?

D joins with a full copy before A leaves. Follow the bytes from the
seal through any number of membership changes. The witnesses for a
delete are reports from distinct disks still in the directory.
-/

namespace QuorumKit.SegmentedLog.History

variable {segment : Segment} {Value : Type} [DecidableEq Value]
  {archive nextArchive : Archive segment Value} {peer : Nat}
  {copy : Inventory Value} {reports : List (Inventory Value)} {data : List Value}

theorem trimmed (applied : archive.trim peer copy = some data) :
    copy.segment = segment ∧ copy.revision = archive.revision ∧ copy.copy = peer ∧ peer ∈ archive.copies ∧
    data = archive.records ∧ data <+: copy.saved := by
  unfold Archive.trim at applied
  split at applied <;> try contradiction
  rename_i excess
  simp only [Archive.inspect] at excess
  split at excess <;> try contradiction
  rename_i current
  simp only [not_or, Decidable.not_not] at current
  split at excess <;> try contradiction
  split at excess <;> try contradiction
  split at excess <;> try contradiction
  rename_i intact

  have fits := List.isPrefixOf_iff_prefix.mp intact
  have same := (Option.some.inj applied).symm.trans (List.prefix_iff_eq_take.mp fits).symm
  exact ⟨current.1, current.2.1, current.2.2.1, current.2.2.2, same, same.symm ▸ fits⟩

theorem fetched (applied : archive.fetch copy = some data) :
    copy.copy ∈ archive.copies ∧ data = archive.records := by
  unfold Archive.fetch at applied
  split at applied <;> try contradiction
  rename_i source
  exact ⟨source.2.2, verified applied⟩

theorem repaired {source : Inventory Value} (applied : archive.repair peer copy source = some data) :
    source.copy ∈ archive.copies ∧ copy.saved <+: data ∧ data = archive.records := by
  unfold Archive.repair at applied
  split at applied <;> try contradiction
  rename_i short
  obtain ⟨bytes, read, rfl⟩ := Option.map_eq_some_iff.mp applied
  obtain ⟨member, same⟩ := fetched read
  subst bytes

  simp only [Archive.inspect] at short
  split at short <;> try contradiction
  split at short <;> try contradiction
  split at short
  · rename_i fits
    have part := List.prefix_iff_eq_take.mp (List.isPrefixOf_iff_prefix.mp fits)
    refine ⟨member, List.prefix_append .., ?_⟩
    exact (congrArg (· ++ archive.records.drop copy.saved.length) part).trans (List.take_append_drop ..)
  · split at short <;> contradiction

theorem expanded (applied : archive.publish peer copy = some nextArchive) :
    copy = ⟨segment, archive.revision, peer, archive.records⟩ ∧ nextArchive.copies = peer :: archive.copies ∧
    peer ∉ archive.retired ∧ nextArchive.records = archive.records := by
  unfold Archive.publish at applied
  split at applied <;> try contradiction
  rename_i checked
  cases applied
  exact ⟨checked.1, rfl, checked.2.2, rfl⟩

theorem removed (applied : archive.retire peer reports = some nextArchive) :
    peer ∈ archive.copies ∧ peer ∉ nextArchive.copies ∧ peer ∈ nextArchive.retired ∧
    archive.complete nextArchive.copies reports ∧
    nextArchive.records = archive.records := by
  simp only [Archive.retire] at applied
  split at applied <;> try contradiction
  rename_i checked
  cases applied
  exact ⟨checked.1, checked.2.1, List.mem_cons_self, checked.2.2, rfl⟩

theorem erase_safe (applied : archive.canErase peer copy reports) :
    copy.segment = segment ∧ copy.revision = archive.revision ∧ copy.copy = peer ∧ peer ∈ archive.retired ∧
    peer ∉ archive.copies ∧ segment.copies.length ≤ archive.copies.length ∧ archive.copies.Nodup ∧
    ∀ other ∈ archive.copies, Inventory.mk segment archive.revision other archive.records ∈ reports := by
  simp only [Archive.canErase, Archive.complete, Bool.and_eq_true, decide_eq_true_eq] at applied
  obtain ⟨⟨seg, rev, target, retired, gone⟩, _, count, distinct, verifiedCopies⟩ := applied
  exact ⟨seg, rev, target, retired, gone, count, distinct, verifiedCopies⟩

/-- Recovery reloads the latest directory. An uncertain save can leave
any prefix of these changes. -/
inductive Changes (first : Archive segment Value) : Archive segment Value → Prop where
  | now : Changes first first
  | add {archive nextArchive : Archive segment Value} {peer : Nat} {report : Inventory Value}
      (prior : Changes first archive) (applied : archive.publish peer report = some nextArchive) :
      Changes first nextArchive
  | drop {archive nextArchive : Archive segment Value} {peer : Nat} {inventory : List (Inventory Value)}
      (prior : Changes first archive) (applied : archive.retire peer inventory = some nextArchive) :
      Changes first nextArchive

theorem Changes.same (run : Changes archive nextArchive) : nextArchive.records = archive.records := by
  induction run with
  | now => rfl
  | add _ applied prior => exact (expanded applied).2.2.2.trans prior
  | drop _ applied prior => exact (removed applied).2.2.2.2.trans prior

/-- Reusing an address never puts the old copy ID back in service. -/
theorem Changes.remembers (run : Changes archive nextArchive)
    (gone : peer ∈ archive.retired) (off : peer ∉ archive.copies) :
    peer ∈ nextArchive.retired ∧ peer ∉ nextArchive.copies := by
  induction run with
  | now => exact ⟨gone, off⟩
  | add _ applied prior =>
    unfold Archive.publish at applied
    split at applied <;> try contradiction
    rename_i fresh
    cases applied
    refine ⟨prior.1, ?_⟩
    intro member
    rcases List.mem_cons.mp member with rfl | already
    · exact fresh.2.2 prior.1
    · exact prior.2 already
  | drop _ applied prior =>
    simp only [Archive.retire] at applied
    split at applied <;> try contradiction
    cases applied
    exact ⟨List.mem_cons_of_mem _ prior.1, fun member => prior.2 (List.mem_of_mem_erase member)⟩

/-- A verified replacement reads the same prefix as the original seal.
The seal proof connects that prefix to the writer's ACKs. -/
theorem after_repair {writerState : Writer segment Value} {disks : ∀ peer, Disk segment peer Value}
    {replies : Nat → List Ack} {fences : Nat → List (Report Value)} {batch : List (Report Value)}
    {expected : Segment} {sealedData : List Value} {entry : Entry Value}
    (runs : ∀ peer ∈ segment.copies, Run writerState.issued (disks peer) (replies peer) (fences peer))
    (heard : Backed writerState fun ack => ack ∈ replies ack.sender)
    (sent : ∀ report ∈ batch, report ∈ fences report.sender)
    (published : Entry.closing.apply segment expected (.publish batch) = .sealed sealedData none)
    (later : Later segment (.sealed sealedData none) entry) (start : entry.archive segment = some archive)
    (changes : Changes archive nextArchive) (read : nextArchive.fetch copy = some data) :
    writerState.issued.take writerState.committed <+: data := by
  apply acknowledged_read runs heard sent published later (copy := copy.saved)
  obtain ⟨next, rfl, _⟩ := sealed later
  simp only [Entry.archive] at start
  split at start <;> try contradiction
  cases start

  unfold Archive.fetch at read
  split at read <;> try contradiction
  rw [changes.same] at read
  exact read

end QuorumKit.SegmentedLog.History
