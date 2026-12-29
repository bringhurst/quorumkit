"""C is down. When can the Registry afford to lose one more voter?"""

from quorumkit.raft import Voters

three = ["a", "b", "c"]
four = [*three, "d"]
up = ["a", "b", "d"]

adding = Voters(four, old_voters=three)
removing = Voters(up, old_voters=four)

print("Adding D:", adding.can_lose(up, 1))
print("Removing C:", removing.can_lose(up, 1))
print("After removal:", Voters(up).can_lose(up, 1))
