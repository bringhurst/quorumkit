import QuorumKit.ABD.Client

/-!
# What if A and B already agree?

Both doors show Steve at version seven. With three doors, Bob already
has the two durable copies he would ask for on the second trip. With
five doors and a propagation threshold of four, he still needs help.
Try both cases next to the two trips in `Client.queried`.
-/

namespace QuorumKit.ABD.Client

variable {α : Type} [DecidableEq α]

/-- Each matching report witnesses a copy on that disk. Record the
same facts the reader would check in a write-back reply. -/
def copies (cell : Cell α) (answers : List (Report α)) : List Ack :=
  (answers.filter fun r => decide (r.cell = cell)).map fun r =>
    ⟨r.request, r.peer, cell.tag, r.cell.tag⟩

/-- Try the short read only on the first successful query. A reader
already copying its answer stays in that phase. -/
def queryWithCopies (group : Group) (answers : List (Report α)) : Client α → Client α
  | .querying id =>
    match select group id answers with
    | some best => propagated group (copies best.cell answers) (.copying id best.cell)
    | none => .querying id
  | state => state

end QuorumKit.ABD.Client
