---
sidebar_label: Fence a worker
---

# The printer that remembered the future

Ada is printing lunar almanacs. Her laptop freezes. You reassign the job
to Bo. Bo prints 10,000 copies that say *Shirley*. Ada's laptop unfreezes
and sends the printer a lovely picture of *Steve*.

How do you tell Ada she's fired if Ada isn't listening?

Tell the printer.

## Give the printer one integer

1. Keep a [versioned assignment](./versioned-value.md) for each printer.
   Change the worker conditionally. The new revision is the fencing token.
2. Have the printer install that positive token if it's at least the
   largest one it has saved. Persist it across restarts. Wait for the
   printer's confirmation before starting the worker.
3. Send the token with every job. In **one transaction**, check that the
   token equals the installed fence and accept the write.

```text
install(8)     → ok
write(7, ...)  → no
install(7)     → nice try
write(8, ...)  → ok
```

Clearing the assignment? Install the new revision even if nobody gets the
job. Until the fence reaches the printer, Ada can still write. Committing
the reassignment in Raft gets you only halfway there.

Authorize both assignment changes and fence installation. Anyone can guess
what comes after 8. If the resource can't check and write atomically,
this recipe won't work. It also won't unprint anything.

See the [single-threaded example](https://github.com/bringhurst/quorumkit/blob/master/examples/recipes/revision.hpp),
`revision_simulation`, and the [Lean proof](https://github.com/bringhurst/quorumkit/blob/master/examples/recipes/Revision.lean)
that a fence never goes backwards. Curator's [lock recipe](https://curator.apache.org/docs/recipes-shared-reentrant-lock/)
describes the lost-connection problem.
