---
slug: /
sidebar_label: Start here
description: Build a replicated service, check a recorded history or try a new placement rule.
---

# QuorumKit

QuorumKit is a distributed systems toolkit for building reliable systems, verifying existing implementations and experimenting with new algorithms.

Choose a question to try with the National Goose Registry.

- <span id="run-an-example" />**[Build a service](./api/index.md).** Correct the name in one file.
  Can a reader still find the change after the writer loses power?
  [Ask two noticeboards](./abd/index.md) or [elect a new leader](./raft/index.md).
- <span id="follow-the-sale" />**[Check an existing system](./storage/recordings.md).** Replay the calls and
  replies from a day when the records moved. Which claims can you check
  from the replies alone? What else does the operator need to record?
- **[Try a new algorithm](./storage/stores.md).** Change how four machines
  share the work of keeping three copies of each record. Count the
  writers and copies on each host.

## Where do you want to start?

- **[Protocol guides](./guides.md).** Follow a decision from a running
  example to the proof in Lean. See how the Registry [combines protocols](./recipes/combining-protocols.md)
  to issue a certified copy.
- **[Build and test](./how-to/build-and-test.md).** Build the SDK,
  interrupt a disk write, check the benchmarks and test a release.
- **[Compare protocols](./protocols/index.md).** Read the papers by
  asking what has to agree, who can fail and how work resumes.
- **[braft adapter](/compat/braft/).** Choose an adapter, replay a
  partition and rehearse a handoff with stock braft.
