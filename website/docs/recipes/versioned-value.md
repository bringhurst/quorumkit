---
sidebar_position: 1
---

# Update a versioned value

Use this recipe when an application needs to change a value only if no one
changed it since a known revision. Examples include publishing a new
configuration and changing a worker assignment. Apache Curator's
[Distributed Atomic Long](https://curator.apache.org/docs/recipes-distributed-atomic-long/)
inspired this recipe.

## Command and result

Assign each client a stable ID and allow one unanswered command per client.
Number commands from one. Submit the client ID, command number, expected
revision, and new value as one Raft log entry.

On apply, look up the client's last command and its receipt. If the number
and command fields match, return the receipt and leave state alone. If the
number matches and the fields differ, reject the command without changing
the value or receipt. If it is the next number, compare the expected
revision to the current revision. A match replaces the value and
increments the revision. Record the outcome and the revision and value seen
by that command, including when the comparison fails. Older numbers and
numbers with gaps leave state alone and have no result.

Return the outcome after the local apply callback. On a timeout or a leader
change, retry the same command with the same ID and number. Do not reuse the
number for a different command. If client state must survive a restart,
store the unresolved command before sending it. A receipt describes the
result of one command at apply time. It does not report the latest value.

## Recovery

Snapshot the value, its revision, and the last command and receipt for each
client in the same application checkpoint. The receipt table grows with the number
of clients. Plan how to retire client IDs before adding a policy to delete
receipts. Reusing retired IDs can make an old command look new.

Check for revision exhaustion before incrementing. Treat a clear as an
update to an empty value and keep counting from that revision. This keeps
an old expected revision from matching a later value.

## Example

The [C++ example](https://github.com/bringhurst/quorumkit/blob/master/examples/recipes/revision.hpp)
implements a single value. The
[Lean model](https://github.com/bringhurst/quorumkit/blob/master/examples/recipes/Revision.lean)
checks that an identical retry returns the recorded result. A different
command with the same number and an older command both leave state alone.
A failed comparison leaves the value alone. The model
assumes that application commands arrive in committed order.

The `revision_simulation` case runs the C++ example with three drivers and
a virtual clock. It loses a reply on the first leader, retries on the next
leader, restores the old leader's snapshot, and checks the results after
another client changes the value.
