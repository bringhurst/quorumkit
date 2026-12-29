import QuorumKit.Zab

/-!
# Can B print Steve yet?

The Registry has approved a new page for the annual report. A sends
both edits before B replies. Can B deliver the caption first?
-/

open QuorumKit.Zab

private def press : Epoch := ⟨7, 1, [1, 2, 3]⟩

private def expect {α : Type} (step : Option α) : IO α := do
  let some result := step | throw (IO.userError "The printer stopped")
  return result

def main : IO Unit := do
  let leader : Leader press String := {}
  let (leader, page) ← expect (leader.propose "Insert page 7")
  let (leader, name) ← expect (leader.propose "Print Steve")

  -- Each accept models a completed save, including A's own copy.
  let blank : Follower press String := {}
  let (a, pageA) ← expect (blank.accept 1 1 page)
  let (_, nameA) ← expect (a.accept 1 1 name)
  let (b, pageB) ← expect (blank.accept 2 1 page)
  let (b, nameB) ← expect (b.accept 2 1 name)

  -- C is offline. Two copies of B's reply still name just one voter.
  let (leader, first) ← expect (leader.commit [pageA, pageB])
  IO.println s!"Commit with B twice: {(leader.commit [nameB, nameB]).isSome}"

  let (leader, second) ← expect (leader.commit [nameA, nameB])
  IO.println s!"Committed: {leader.committed}"

  -- Both edits are durable. B still needs the page before it can deliver the caption.
  IO.println s!"Print the name first: {(b.deliver 1 second).isSome}"

  let (b, insert) ← expect (b.deliver 1 first)
  IO.println insert

  let (_, printName) ← expect (b.deliver 1 second)
  IO.println printName
