---
sidebar_label: Fence a worker
---

# The printer that remembered the future

The shop has a lucrative sideline printing lunar almanacs. Ada is about
to send the printer a lovely picture of *Steve* when her laptop freezes.
By the time the Moon is called *Shirley*, you've reassigned the print
job to Bo. He sends 10,000 copies to press.

Ada's laptop wakes up. It has exactly one thing on its mind.

How do you tell Ada she's fired if Ada isn't listening? Tell the printer.
It's the one place both jobs have to go.

## Give the printer one integer

Give the printer its own [versioned value](./versioned-value.md): the
name of the worker allowed to use it. This counter tracks **assignments**.
Renaming the Moon doesn't put anybody in charge of the printer.

1. Change the worker conditionally. The new revision is the fencing token.
2. Have the printer install that positive token if it's at least the
   largest one it has saved. Persist it across restarts. Wait for the
   printer's confirmation before starting the worker.
3. Send the token with every job. In **one transaction**, check that the
   token equals the installed fence and accept the write.

Say Ada held assignment 7 and Bo just got 8. Here's what the printer
sees when Ada's laptop wakes up, even if it retries the installation:

```text
install(8)     → ok
write(7, ...)  → no
install(7)     → nice try
write(8, ...)  → ok
```

Move Ada's `write(7, ...)` up one line. Now it works! Until the fence
reaches the printer, Ada can still write. That's why Bo waits for the
confirmation, and why you must install a new revision even when you're
clearing the assignment and nobody gets the job.

Authorize both assignment changes and fence installation. Anyone can guess
what comes after 8. If the resource can't check and write atomically,
this recipe won't work. It also won't unprint anything.

See the [single-threaded example](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/recipes/revision.hpp),
`revision_simulation`, and the [Lean proof](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/recipes/Revision.lean)
that a fence never goes backwards. Curator's [lock recipe](https://curator.apache.org/docs/recipes-shared-reentrant-lock/)
describes the lost-connection problem.
