import QuorumKit.SWIM.History

/-!
# How many times will B repeat the rumor?

B has room for one report per packet and two tries per report. Lose
both copies. A late duplicate must not buy two more tries.
-/

namespace HistoryTests.SWIMGossip
open QuorumKit.SWIM

private def probe : Probe := ⟨1, 8, 4, 3⟩
private def ping : Packet := ⟨3, .ping probe⟩
private def ack : Packet := ⟨2, .ack probe⟩
private def request : Packet := ⟨2, .request probe⟩
private def relay : Packet := ⟨1, .forwarded probe⟩

private def c : Report := ⟨3, 7, .suspect⟩
private def d : Report := ⟨4, 0, .left⟩
private def e : Report := ⟨5, 0, .alive⟩
private def off : Gossip := { copies := 0 }
private def empty : Gossip := { copies := 2 }
private def both := (empty.record c).record d

#guard empty.attach 1 ping = (empty, ⟨ping, []⟩)
#guard both.attach 0 request = (both, ⟨request, []⟩)
#guard ((off.record c).attach 1 ping).2 = ⟨ping, []⟩
#guard (both.attach 2 ping).2 = ⟨ping, [c, d]⟩
#guard (both.attach 10 request).2 = ⟨request, [c, d]⟩

-- Give the next slot to a report that hasn't traveled yet. Ties go
-- to the first arrival. Even the last copy leaves the packet intact.
private def once := (both.attach 1 ping).1
private def twice := (once.attach 1 ack).1
private def three := (twice.attach 1 relay).1
private def done := (three.attach 1 request).1

#guard (both.attach 1 ping).2 = ⟨ping, [c]⟩
#guard (once.attach 1 ack).2 = ⟨ack, [d]⟩
#guard (twice.attach 1 relay).2 = ⟨relay, [c]⟩
#guard (three.attach 1 request).2 = ⟨request, [d]⟩
#guard done.attach 2 ping = (done, ⟨ping, []⟩)
#guard done.record c = done
#guard done.record { c with state := .alive } = done
#guard done.record { d with state := .dead } = done

-- A new report for C replaces all pending copies. D keeps its count.
private def answer : Report := ⟨3, 8, .alive⟩
private def fresh := (twice.record e).record answer
private def last := (fresh.attach 2 ack).1

#guard once.record c = once
#guard once.attach 0 ack = (once, ⟨ack, []⟩)
#guard ((once.record answer).attach 1 ping).2.reports = [d]
#guard ((once.record answer).attach 2 ping).2.reports = [d, answer]
#guard fresh.record c = fresh
#guard fresh.record { c with state := .left } = fresh
#guard (fresh.attach 2 ack).2 = ⟨ack, [e, answer]⟩
#guard (last.attach 4 ping).2 = ⟨ping, [d, e, answer]⟩
#guard ((last.attach 4 ping).1.attach 4 ping).2.reports = []
#guard ((done.record answer).attach 1 ping).2 = ⟨ping, [answer]⟩
#guard ((done.record { c with state := .dead }).attach 1 ping).2 =
  ⟨ping, [⟨3, 7, .dead⟩]⟩

-- A sends to two helpers in one step. Charge each packet once.
private def oneTry : Gossip := { copies := 1 }
private def helpers := (oneTry.record c).record d
private def other : Packet := ⟨6, .request probe⟩

#guard (helpers.attach 1 request).2 = ⟨request, [c]⟩
#guard ((helpers.attach 1 request).1.attach 1 other).2 = ⟨other, [d]⟩
#guard ((helpers.attach 2 request).1.attach 2 other).2 = ⟨other, []⟩

-- B sent two copies. No later packet can repeat this exact suspicion.
example {g : Gossip} {more : List Report} (run : History.Spread 2 g (c :: c :: more)) :
    c ∉ more := by
  have limit := run.copies_sent c
  simp at limit
  exact List.count_eq_zero.mp (by omega)

end HistoryTests.SWIMGossip
