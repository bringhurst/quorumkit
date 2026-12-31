import QuorumKit.SegmentedLog.History.Availability

/-!
# When can a repaired follower lead?

Start with a disk outside the in-sync set. Keep any prefix it shares
with the leader. Show that truncation, fetch and sync give it the
leader's bytes. A metadata decision can now add the disk. A second
decision can elect it, even if the other disks cannot answer a read.
-/

namespace QuorumKit.SegmentedLog.Replication.History

variable {α : Type} {s t : State α} {peer epoch cut : Nat}

-- A second update of the same disk leaves every other disk alone.
private theorem overwrite (s : State α) (peer : Nat) (first second : Replica α) :
    (s.put peer first).put peer second = s.put peer second := by
  simp [State.put, funext_iff]
  intro id
  split <;> rfl

private theorem put_metadata (s : State α) (peer : Nat) (copy : Replica α) :
    (s.put peer copy).metadata = s.metadata := rfl

private theorem written (s : State α) (peer : Nat) (copy : Replica α) :
    (s.put peer copy).copies peer = copy := by simp [State.put]

variable [DecidableEq α] {policy : Policy} {observed : List (List α)}

/-- Each successful step contributes an observation, even when it leaves
all committed bytes unchanged. No atomic repair operation is assumed. -/
theorem Run.rejoin (run : Run policy s observed) (joined : s.rejoin policy epoch peer cut = some t) :
    ∃ later, Run policy t later := by
  simp only [State.rejoin, bind, Option.bind_eq_some_iff] at joined
  obtain ⟨_, _, _, trim, _, fetch, _, sync, change⟩ := joined
  exact ⟨_, (((run.move trim).move fetch).move sync).move change⟩

/-- A disk can keep a verified prefix or refetch from zero. It needs the
current leader, both disks and a metadata quorum to finish this schedule.
Only the leader's committed prefix becomes readable after the election. -/
theorem Run.repaired (run : Run policy s observed) (assigned : peer ∈ s.metadata.assigned)
    (outside : peer ∉ s.metadata.eligible) (live : (s.copies peer).online) (leader : s.primary.online)
    (fits : cut ≤ (s.copies peer).saved.length) (common : (s.copies peer).saved.take cut <+: s.primary.log) :
    ∃ joined elected, s.rejoin policy s.metadata.epoch peer cut = some joined ∧
      (joined.copies peer).saved = s.primary.log ∧ joined.high = s.high ∧
      joined.step policy joined.metadata.epoch (.configure peer [peer]) = some elected ∧
      elected.read = some s.committed := by
  have member := run.survives.1.eligible
  have other : peer ≠ s.metadata.leader := fun same => outside (same ▸ member)
  let kept := (s.copies peer).saved.take cut
  let trimmed := s.put peer { saved := kept }
  let copied := s.put peer { saved := kept, pending := s.primary.log.drop kept.length }
  let synced := s.put peer { saved := s.primary.log }

  -- The cut names the first record to discard. The fetch replaces any
  -- old pending data. Only the following sync makes that suffix durable.
  have trim : s.step policy s.metadata.epoch (.truncate peer cut) = some trimmed := by
    simp [State.step, Action.addressed, assigned, other, live, fits, outside, trimmed, kept]

  have fetch : trimmed.step policy s.metadata.epoch (.fetch peer) = some copied := by
    have same : trimmed.primary = s.primary := by simp [trimmed, State.primary, State.put, Ne.symm other]
    have shared : kept <+: s.primary.log := common
    simp only [State.step, State.fetch, same]
    simp [Action.addressed, leader, trimmed, copied, overwrite, written, put_metadata, other, assigned, shared]

  have sync : copied.step policy s.metadata.epoch (.sync peer) = some synced := by
    have equal : kept ++ s.primary.log.drop kept.length = s.primary.log := List.prefix_iff_eq_append.mp common
    simp [State.step, Action.addressed, assigned, copied, synced, put_metadata, written, overwrite]
    change s.put peer { saved := kept ++ s.primary.log.drop kept.length } = synced
    rw [equal]

  -- The leader's disk covers the high watermark. The repaired copy also
  -- has any pending tail. That tail gives the new leader no extra commits.
  let m := { s.metadata with epoch := s.metadata.epoch + 1, eligible := peer :: s.metadata.eligible }
  let joined := { synced with metadata := m }
  have change : synced.step policy s.metadata.epoch (.configure s.metadata.leader m.eligible) = some joined := by
    have covered : s.committed <+: s.primary.log :=
      (List.take_prefix _ _).trans (List.prefix_append _ _)
    have ready : synced.confirms s.committed peer := by simp [State.confirms, synced, State.put, covered]
    have same : synced.copies s.metadata.leader = s.primary := by
      simp [synced, State.primary, State.put, Ne.symm other]

    -- Everyone else was already eligible. The original assignment
    -- still contains those disks, including the leader.
    have existing : ∀ id ∈ s.metadata.eligible, id ∈ s.metadata.assigned ∧
        (id ∈ s.metadata.eligible ∨ synced.confirms s.committed id) :=
      fun _ old => ⟨run.roster.subset old, Or.inl old⟩
    have sameMetadata : synced.metadata = s.metadata := rfl
    have committed : s.primary.saved.take synced.high = s.committed := rfl
    simp [State.step, Action.addressed, State.configure, same, guard, leader, Metadata.change, joined, m,
      member, outside, run.roster.eligible, assigned, List.all_eq_true, sameMetadata, committed, ready]
    rw [ite_eq_left existing]
    rfl

  have done : s.rejoin policy s.metadata.epoch peer cut = some joined := by
    simp [State.rejoin, guard, outside, trim, fetch, sync, change, m]

  -- Reuse the ordinary election rule on the state reached by all four
  -- steps. Its read stops at the same high watermark as the old leader's.
  obtain ⟨_, reached⟩ := run.rejoin done
  obtain ⟨elected, step, read⟩ := reached.takeover (leader := peer) List.mem_cons_self
    (by simp [joined, synced, State.put])
  refine ⟨joined, elected, done, by simp [joined, synced, State.put], rfl, step, ?_⟩
  simpa [joined, synced, m, State.committed, State.primary, State.put, Ne.symm other] using read

end QuorumKit.SegmentedLog.Replication.History
