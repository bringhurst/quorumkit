import QuorumKit.Placement.Check

/-!
# Does every legal assignment pass?

The inventory gives each ID one meaning. Use that fact to recover the
allocator's list one disk at a time. Then both sides ask the same policy
question about the same stores.
-/

namespace QuorumKit.Placement.History

variable {pool selected : List Store} {ids : List Nat} {policy : Policy}

private theorem find_store (unique : (pool.map Store.id).Nodup) {disk : Store}
    (present : disk ∈ pool) : pool.find? (·.id == disk.id) = some disk := by
  induction pool with
  | nil => contradiction
  | cons first rest ih =>
    rcases List.mem_cons.mp present with rfl | later
    · simp
    · obtain ⟨fresh, tail⟩ := List.nodup_cons.mp unique

      -- A match before disk would put its ID in the inventory twice.
      have skip : first.id ≠ disk.id := fun same =>
        fresh (same.symm ▸ List.mem_map_of_mem later)
      simp [skip, ih tail later]

private theorem resolved (found : resolve pool ids = .ok selected) :
    selected.map Store.id = ids ∧ ∀ disk ∈ selected, disk ∈ pool := by
  -- Each lookup consumes one ID. The induction hypothesis will need
  -- the shorter list of stores returned by the remaining lookups.
  induction ids generalizing selected with
  | nil =>
    simp [resolve] at found
    simp [found]
  | cons id rest ih =>
    simp only [resolve] at found
    split at found
    · contradiction
    rename_i disk lookup

    -- An unknown ID anywhere would have failed the whole recording.
    cases tail : resolve pool rest with
    | error =>
      rw [tail] at found
      contradiction
    | ok others =>
      rw [tail] at found
      cases found

      -- The lookup gives us both the ID and membership in the pool.
      -- The induction hypothesis gives those facts for every later ID.
      have name := List.find?_some lookup
      simp only [beq_iff_eq] at name
      obtain ⟨names, present⟩ := ih tail
      simpa [name, names, List.mem_of_find?_eq_some lookup] using present

private theorem recover (unique : (pool.map Store.id).Nodup)
    (present : ∀ disk ∈ selected, disk ∈ pool) :
    resolve pool (selected.map Store.id) = .ok selected := by
  -- Start with the allocator's list. Looking up each ID must rebuild
  -- the list in its original order, including the first disk as writer.
  induction selected with
  | nil => rfl
  | cons first rest ih =>
    have head := find_store unique (present first List.mem_cons_self)
    have tail := ih (fun disk member => present disk (List.mem_cons_of_mem _ member))
    simp [resolve, head, tail, Except.map]

theorem check_iff : check policy pool ids = .ok selected ↔
    policy.valid ∧ consistent pool ∧ selected.map Store.id = ids ∧
    (∀ disk ∈ selected, disk ∈ pool) ∧ policy.legal selected := by
  constructor
  · intro success
    -- Each failed guard returns an error. Only the last branch can
    -- produce the stores named in the successful result.
    cases valid : policy.valid <;> simp [check, valid] at success
    cases inventory : consistent pool <;> simp [inventory] at success
    cases found : resolve pool ids with
    | error => simp [found] at success
    | ok assignment =>
      cases legal : policy.legal assignment <;> simp [found, legal] at success
      subst selected

      obtain ⟨names, present⟩ := resolved found
      exact ⟨rfl, rfl, names, present, legal⟩
  · rintro ⟨valid, inventory, rfl, present, legal⟩
    -- Inventory consistency lets us recover this particular assignment,
    -- including a writer the selector would rank last.
    have unique := of_decide_eq_true (Bool.and_eq_true_iff.mp inventory).1
    simp [check, valid, inventory, recover unique present, legal]

end QuorumKit.Placement.History
