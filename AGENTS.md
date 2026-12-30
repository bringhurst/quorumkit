# Working on QuorumKit

Start with [one vote](website/docs/raft/architecture-overview.md).
Follow it from the host to Lean and back to disk. A grant can leave the
machine only after the vote survives a crash.

## Which copy should Bob read?

Put the decision in executable Lean and prove what it returns. For
example, `ABD.Native.select` picks the report to copy. The proof in
`ABD/History/Native.lean` shows which bytes that peer number names.
Call the compiled rule through the C API. Keep proofs out of the runtime.

Build thin bindings for C, C++, Java, Python and Rust. Share the native
driver when callers need the same steps. Keep language code focused on
types, ownership, errors and host I/O. Test each binding with the same
inputs. Use Go only to generate or check independent test data. Keep Go
out of application APIs, packages and normal builds.

QuorumKit is unreleased. Keep one current API and format for each job.
Change callers, fixtures and guides together. Remove obsolete paths.
Reject unknown formats. Never reset an existing voter after a failed
reopen. Preserve stock braft interoperability. Keep Apache ZooKeeper
checks local to Zab and stock etcd checks local to Raft.

## Python

Use pytest for every Python test. Run it with `uv run --locked pytest`.
Use `tmp_path` for test files and `monkeypatch` for changes to shared state.
Check the wheel with `./api/python/test.sh` and the SDK library directory.

Use dataclasses for records. Use dictionaries to look them up by key.
Keep related fields together. If a type is hard to read, simplify the data
or the function. Fix warnings at the source. Run the [Python checks](website/docs/how-to/build-and-test.md#check-the-python-code)
with Ruff, Black, isort, ty and strict mypy before sending a patch.

## Lean proofs

Prove every step. Never use `sorry`, `admit`, `sorryAx` or any other
proof placeholder anywhere in this repository, even temporarily. This
includes tests, examples and Lean snippets in the docs.

Never hide a gap behind a macro, a new axiom or a disabled warning.
The [axiom audit](tests/lean/axiom_audit.lean) allows only `propext`,
`Classical.choice` and `Quot.sound`.

## Where a change belongs

Start at [api/](api/README.md) for a caller in each language. Put examples
under the language that runs them. Keep the Lean programs in `lean/examples/`
and the protocols and proofs in `lean/QuorumKit/`.

Read the [Lean module guide](lean/README.md) before adding an import.
Keep `Foundation` and `Specification` independent. A protocol's history
proof connects its rules to the caller's contract.

- `lean/QuorumKit/Foundation/` holds shared operations on data and proofs
  about them. Count list positions here. Check voter IDs and duplicates in Raft.
- `Foundation/Overlap.lean` counts the honest witnesses on two receipts.
  `tests/simulation/byzantine/` models a signer who can lie. Keep its
  signed reports and recovery rules separate from the crash protocols.
  Run `byzantine_drawing` to race two BPCon ballots with one liar.
  Check the shortest runs with two winners after counting one page twice and
  forgetting a promise. `CheckReports` tries every story B can tell.
  `bpcon_replay` runs both schedules against the C voters. Keep
  `byzantine/history.hpp` independent of the driver. Count possible
  choices before sending the votes. An old disk must expose two.
- `lean/QuorumKit/BPCon/History/PCon/Steps.lean` models the intermediate
  protocol in Lamport's §4. Keep permission (1c) and instruction (2a)
  separate. `PCon.Run.safe` follows a chain of permissions. Run
  `HistoryTests.PCon` to skip a ballot's vote. Keep these proofs out of
  the native archive and independent of ordinary Paxos histories.
  Start with [C's notebook](website/docs/bpcon/index.md). Run
  `lean/examples/bpcon/Witness.lean` to erase C's approval between ballots.
  `BPCon/Justification.lean` checks BP3a and BP3c with condition (b′).
  Keep the fixed faulty set in `BPCon/History/Quorum.lean`. Only the
  proof knows who can lie. `View.permits` projects a checked report set
  onto PCon. `HistoryTests.Justification` uses a later approval from a
  voter outside the three replies that pass the vote check.
  `BPCon/Acceptor.lean` separates approvals (2av) from votes (2b).
  Follow `HistoryTests.Approvals` through a promise between the two.
  `Recorded.page` checks a delayed report against all earlier saves.
  Follow a signed 1b from `Native.Answer` through `sameAnswer` and
  `Pages.reports` in `BPCon/History/Reports.lean`. Keep the vote flag
  and the length of each name under the signature. `HistoryTests.Reports`
  tries to turn C's approval into a vote by changing one byte.
  `View.one_instruction` in `BPCon/History/Certificate.lean` follows the
  honest voter shared by two sets of approvals.
  `BPCon/History/Steps.lean` lets a faulty voter sign any statement
  in its own name. Follow `World.Has` in `Mapping.lean` to see which
  approval issues an instruction. `Run.move` in `Refinement.lean`
  checks each event against PCon. `HistoryTests.BPCon` loses the
  votes and recovers without the faulty signer.
  `BPCon/Native/Encoding.lean` rebuilds the bytes each voter signs.
  `Native/Records.lean` reads reports and voter images. Check the whole
  record, including the drawing and seat. `History/Records.lean` proves
  `reopen` for a store that returns its latest complete image. Run
  `HistoryTests.Images` to cut a vote and two approvals at every byte.
  `BPCon/Native/Save.lean` pairs a new image with the text to sign.
  `History/Save.lean` connects the pair to the same step in the proof.
  Run `HistoryTests.Saves` to reopen D between its approval for Shirley
  and its vote for Steve. Keep the C entry points in `BPCon/Native.lean`.
  `sameSubject` in `BPCon/History/Native.lean` proves that
  one body has one meaning. `Signatures.learned` connects a successful
  check to the learner. Follow the byte fixture in `HistoryTests.Signed`.
  `QUORUMKIT_BUILD_BPCON=ON ./test.sh` adds the `BPConNative` archive
  and OpenSSL to the C library. Keep the crash protocols independent.
  `api/c/src/bpcon/voter.c` checks signed pages and approvals before asking
  Lean for the next save. Run `bpcon_voter` to recover the cover drawing
  with B offline. Run `bpcon_full` to fill voter 63's approval column.
  `api/c/src/bpcon/signatures.c` checks both signatures and builds the
  roster fingerprints. `verify.c` checks all the votes. `bpcon_c` reads
  the test receipt and `bpcon_sign` signs a full 64-voter receipt.
  Match `api/c/bpcon-abi.txt`, the C++ namespace and the Java bridge. The
  link must fail if a caller expects smaller key or signature buffers.
  `api/cpp/src/bpcon/verifier.cpp` checks a borrowed `Certificate` and
  returns either a `Rejection` or a `VerifiedDecision` that owns the
  drawing and value. `bpcon_cpp` discards both inputs before reading it.
  `api/cpp/src/bpcon/voter.cpp` borrows one signing identity per voter.
  Keep `Save` ahead of `Sign` in `Publish`. `bpcon_desk` cuts power on
  both sides of each call. Pass the bytes from `Pack` to `Verify`.
  `org.quorumkit.bpcon.Verifier` calls that check through `api/java/native/bpcon/`
  before decoding a name. Keep the codec outside the downcall. Compare the
  JDK and Go signatures in `VerifierTest`. `bpcon.Client` asks each
  desk for a receipt under one deadline. Check each reply with the
  same verifier. `ClientTest` leaves one desk silent and passes the
  good receipt over a loopback socket. `api/java/native/bpcon/voter.cpp`
  returns the image and text from C. Keep the order check, disk write
  and both signatures in Java. `bpcon.VoterTest` checks the Go receipt
  and restarts at each save and signing call. `bpcon.FileIdentity` checks
  both keys, locks a private directory and marks the first save. Check a
  missing image and a missing mark in `FileIdentityTest`.
  `bpcon.ExchangeTest` hands D's disk to C++ between approval and vote.
  Check the lock from both processes. Reopen D in Java and use its vote
  in the next ballot. With OpenSSL 3.5 or later, run
  `cd api/java && ./gradlew build -Pbpcon=true && ./test-guide.sh`.
- `lean/QuorumKit/Specification/` states what callers can observe.
  Describe the answers using just the calls, proposals or delivered lists.
  `Specification/Consensus.lean` asks what two learners can announce
  for one drawing. Compare `Paxos/History/Consensus.lean` with
  `BPCon/History/Consensus.lean`. Which votes can each learner count?
  `HistoryTests.Consensus` rejects a second announcement, two winners
  and a name nobody proposed.
- [Follow Bob's fee](website/docs/storage/receipts.md) through a move.
  `Specification/Storage.lean` names a charge by lineage and offset.
  Keep `tests/simulation/storage/history.py` independent of the rules.
  `Sharding/Arc.lean` gives a cut to the second child. Check both ends
  in `HistoryTests.Sharding` and [split at zero](website/docs/storage/ring.md).
  [Close a segment](website/docs/storage/seal.md) after two lost links.
  Follow a [transaction](website/docs/storage/decision.md) through
  one decision slot and a slot per group. Test [placement](website/docs/storage/stores.md)
  against every legal triple. Keep [reports](website/docs/storage/exchange.md)
  separate from the decision to replace a copy.
  Check a [slow stream](website/docs/storage/stream.md) through a reconnect.
  [Race neighboring edits](website/docs/storage/transfer.md) with one
  restart. Keep the map decision and the application logs separate.
  After `./test.sh`, run `uv run --locked pytest tests/simulation/storage`.
- `lean/QuorumKit/SWIM/Probe.lean` asks a neighbor to try a silent
  printer. [Run the probe](website/docs/swim/index.md) with the last
  reply missing. `SWIM/History.lean` checks which timer and sender can
  finish the probe. `HistoryTests.SWIM` repeats a probe in the same
  clock tick. Keep the detector independent of the voting protocols.
  `SWIM/Reports.lean` keeps one observer's view of one node. Save the
  subject's incarnation at probe start. Run `lean/examples/swim/Reports.lean`
  to see C answer a suspicion. `Seen.stale` in `SWIM/History/Reports.lean`
  covers reports, probes and alarms from an earlier incarnation.
  `SWIM/Gossip.lean` counts each send before the network can lose it.
  `Spread.copies_sent` in `SWIM/History/Gossip.lean` follows a report
  through replacements and duplicates. Run `lean/examples/swim/Gossip.lean`
  to change how much fits on B's reply.
  `SWIM/Detector.lean` handles one event at a time. Delay C's ACK in
  [the detector example](website/docs/swim/detector.md). Open
  `SWIM/History/Detector.lean`. `Session.sample` finds the incarnation
  A saw at probe start. `Session.spread` counts sends to both helpers.
  [Measure a pause](website/docs/swim/delays.md) with four detectors.
  Run `tests/simulation/swim/schedule.cpp` and `Delays.lean` on the
  same samples. Predict each event and packet in `reference.py` without
  calling either host. Compare all three traces before counting misses
  and false alarms.
  [Try Lifeguard](website/docs/swim/pace.md) on the same schedules.
  `SWIM/Lifeguard/Probe.lean` sets the next two timers. B sends a NACK
  and then forwards C's answer in `HistoryTests.LifeguardProbe`.
  [Count who missed C](website/docs/swim/confirm.md) separately.
  `SWIM/Lifeguard/Suspicion.lean` tracks each origin across relays.
  `Counted.step` checks that each origin counts once per report.
  [Warn C on a ping](website/docs/swim/buddy.md) with `SWIM/Lifeguard/Buddy.lean`.
  Follow `delivered` from the helper to C. Compare `crowded` and
  `crowded+buddy` with one gossip slot each. Keep these experiments in Lean.
  [Cut an ACK](website/docs/swim/wire.md) inside its last report.
  `SWIM/Wire.lean` checks the sender on each hop. Follow `delivery`
  in `SWIM/History/Wire.lean` back to `Detector.step`. Check every send
  against the Python encoder, including packets lost in the simulation.
  `QUORUMKIT_BUILD_SWIM=ON ./test.sh` links the `SWIMNative` archive.
  Follow [the printer in C](website/docs/swim/c.md) through `SWIM/Native.lean`.
  `accepted` in `SWIM/History/Native.lean` checks one step. `swim_c`
  tries a short ACK and reads the old timers after each refusal.
  [Run the C++ example](website/docs/swim/cpp.md) to delay C's reply
  until the next probe. Each `swim::Step` owns its packets and timers.
  `swim_cpp` closes B before A reads the reply B sent.
  In `api/java/`, run `./gradlew build -Pswim=true && ./test-guide.sh`.
  [Run the printer probe](website/docs/java/probe.md) with gossip off.
  `swim.DetectorTest` checks the ACK and the alarm. Match `NativeStep`
  to `quorumkit/swim.h` and keep the C views inside the downcall wrapper.
  [Compare two alarms in Python](website/docs/swim/python.md). Run
  `api/python/test.sh` with the installed library directory. Pass the
  whole timer to `swim.Detector.timeout`. `test_swim.py` checks that
  a late reply can bring a new report during the next probe.
  [Wake A up late in Rust](website/docs/swim/rust.md). Run `api/rust/test.sh`
  with the same SDK. Keep borrowed arrays in `swim/native.rs`. `tests/swim.rs`
  drops the helper before the observer reads its reply.
- `lean/QuorumKit/Zab/` runs the broadcast phase in one synchronized
  epoch. Follow [the printer](website/docs/zab/index.md) from `propose`
  through `deliver`. Count the primary's ACK after its own save.
  `Zab/History.lean` checks the disks behind a COMMIT. `HistoryTests.Zab`
  uses B and C with A's disk empty. Keep Zab out of the native archive.
  `Zab/Packet.lean` reads one binary Jute record. Check both copies of
  the transaction ID before handing a proposal to the voter. Follow
  `proposal_id` in `Zab/History/Packet.lean` and `HistoryTests.ZabPackets`.
  Run `cd api/java && ./gradlew zookeeperInterop` to compare Jute packets
  and votes with Apache ZooKeeper. Keep the server classes in the
  `zookeeper` source set. `tests/interop/zab/` passes records through files.
  Run `./gradlew stockZooKeeperInterop` in `api/java` to start one voter.
  Check each Lean delivery against its disk log and replay the edits in
  ZooKeeper's `DataTree`.
- `lean/QuorumKit/ABD/` owns register tags, server updates, query replies
  and write-back. Read `Specification/AtomicRegister.lean` for the caller's
  contract and `ABD/History/Read.lean` for the quorum witness. Pass each
  reply's own request and tags to `ABD/Native.lean`. Check short batches
  with `HistoryTests.ABD` and `ShortBatches` in `tests/c/abd/sign.c`.
  Follow the [sign](website/docs/abd/index.md) through
  `ABD/History/Linearizability.lean`.
  `ABD/Replica.lean` runs one peer. Follow `beginCall` through `stage`
  and `Disk.publish` in `ABD/Storage.lean`. `History.start_saved` checks
  the first request after a restart. Run `HistoryTests.SignSteps` to
  deliver Shirley during Bob's write-back and restart B after two writers race.
  `ABD/Records.lean` and BPCon share `Foundation/BigEndian.lean` for
  integer fields. `History.recover_image` checks both counters and the
  whole value. Run `HistoryTests.SignRecords` to cut each record at
  every byte and change the writer policy before opening B's disk.
  `ABD/Copies.lean` tries finishing a read from matching query replies.
  `ABD/History/Copies.lean` finds the disk and time behind each reply.
- `lean/QuorumKit/Paxos/` holds the ballot, acceptor, proposer, learner and
  quorum rules. One drawing and a log use the same slot rule. Follow a
  saved promise through the votes that choose a value in `Paxos/History/`.
  `Ballot.next` picks the first number above the highest ballot seen.
  Include the saved promise after a restart. Follow `next_promise` in
  `History/Ballot.lean` into `Step.promise`. Ring uses the same sequence.
  Fast gives each peer two columns. `History.Fast.next_round` checks
  the coordinator and the kind of round. Run `HistoryTests.Ballots`
  to see which peer can use the last number.
  Use `Promise.validBatch` in `Proposer.lean` before selecting a vote.
  `Reached.valid_batch` in `History/Steps.lean` checks a distinct set
  of genuine replies after later writes. The host authenticates each
  sender and keeps the command bytes indexed by peer.
  `Native.prepareFull` closes a count quorum on the first page from
  its last voter. Wait for all pages before selecting any command.
  Follow `freeze_prepare` in `History/Prepare.lean` into `Step.freeze`.
  `History.Fast.prepared` checks the same count for both kinds of round.
  `History/Mask.lean` checks the bits in the host's reply mask against
  the names on the replies. Check membership before shifting. Count
  each sender once per proposal. Try two replies from the same voter
  in `HistoryTests.Takeover` and `HistoryTests.Columns`.
  `History/Accepted.lean` traces each reply to the owner's vote at
  the same ballot and slot. Run `LateAcceptance` in `paxos_cpp` to
  deliver B's reply for Shirley while A counts votes for Steve.
  `Families.lean` names minimal prepare and accept sets with bit masks.
  `Families.intersect` finds a common voter. `History/Families.lean`
  traces a follower's vote to the owner's prepare. Both quorum rules
  use `Protected.preserves` in `History/Agreement.lean`. Follow a
  named set through a checkpoint in `History/FamilyRecovery.lean`.
  `Family.Mirrors.issue` checks each proposal against the full log. Check each
  failure set in `HistoryTests.Grid` and both choices in `HistoryTests.Columns`.
  `quorumkit_paxos_families_create` copies the masks and checks the policy
  once. `History.select_family_command` verifies the command lookup.
  `paxos_grid_c` checks all pairs of three-peer tables against a partition
  test. Keep count thresholds on their own fast path.
  `Steps.lean` models saves and restarts. `Reachable.lean` builds an
  `Execution` from those steps. Compare `HistoryTests/Takeover.lean` with
  `HoleBeforeAChosenSlot` in `tests/cpp/paxos/driver_smoke.cpp`.
  `History/Marker.lean` traces a read marker to its first owner.
  `History/Read.lean` uses that owner's empty slot to prove freshness.
  `Checkpoint.lean` closes a prefix. `History/Checkpoint.lean` compares
  the remaining votes with a full disk and replays the commands between cuts.
  `Recovery.lean` waits for the greatest reported cut. Pass the cuts
  in peer order to `Native.checkpointSource`. `offers.checkpoint_source`
  in `History/Recovery.lean` checks the row index. Run `paxos_compact`
  to see C catch up while it waits for B's promise.
  `History/Compaction.lean` records each cut at send time. Check every
  event against the full notebook in `History/Refinement.lean`.
  `Journal.lean` replays promises, votes and checkpoints in save order.
  `Compaction.Run.replay` in `History/Journal.lean` proves each peer
  recovers the same disk. `HistoryTests.Journal` checks repeat accepts,
  read markers and a vote during transfer. The proof assumes the store
  returns exactly the published prefix.
  `Journal.checkVote` tells the direct log when it can reuse a save.
  The host compares the complete entries. `History.check_vote` checks
  that comparison against `Compact.accept` and `Journal.vote`. Run
  `retry` in `tests/c/paxos/drawing.c` at the last open slot.
  `Journal/Cursor.lean` checks the base, sequence and published byte
  count. `Cursor.planned` and `History.plan_save` prove each save fits
  the segment and every field reaches the host intact. Check `LastBatch`
  and `FullTakeover` in `tests/cpp/paxos/batch.cpp` when changing limits.
- `Paxos/Fast.lean` checks the highest round in a prepare. In a split
  fast round count the votes each caption could have won. Follow the
  common voter in `Paxos/History/Fast/Quorum.lean` through `pick_possible`
  in `Fast/Selection.lean`. `Drawing.forces` in `Paxos/History/Fast.lean`
  carries a winner through every higher prepare. `Fast/Steps.lean`
  records promises, invitations, votes and restarts. `Run.drawing`
  in `Fast/Reachable.lean` derives the agreement premises from those
  events. Run `HistoryTests.FastDrawing` to lose a whole set of replies.
  `HistoryTests.Fast` tries every choice of counts on five peers.
  `api/c/src/paxos/fast.c` passes the whole command to `Paxos/Native/Fast.lean`.
  `History.Fast.invite_command` checks the row returned to the host.
  `History.Fast.learned_mask` counts only replies for the same round
  and command. Check Steve's four votes in `HistoryTests.FastDrawing`.
  `fast_paxos_c` tries every way of hiding two of five voters.
  `api/cpp/src/paxos/fast/drawing.cpp` freezes one invitation. Follow a
  proposal from `Propose` to `Cast`, `Report` and `Hear`. A restart
  needs only the promise and the last vote. Check the last voter's
  interrupted save in `fast_paxos_cpp`. Keep direct Paxos, Fast and
  Ring separate in `tests/lean/axiom_audit.lean`.
- `Paxos/Ring.lean` checks one unicast voting path. Keep the route with
  the promise. Pass the full value to the successor after saving the vote.
  `Paxos/History/Ring.lean` projects these events onto ordinary Paxos.
  Check `Run.one_route`, `Run.chosen` and `Notice.chosen` before changing
  a hop. `api/c/src/paxos/ring.c` passes the saved path and the incoming
  prefix to `Paxos/Native/Ring.lean`. `History/Ring/Native.lean` checks
  the host's command comparison. Run `ring_paxos_c` to follow both
  ballots. `api/cpp/src/paxos/ring/` owns the one-slot unicast peer, disk
  and wire records. Follow `Collect` into `Advance` and `Announce`.
  `ring_paxos_cpp` cuts power on both sides of each promise and vote.
  `paxos_ring` tries two paths ending at B. `paxos_ring_replay` checks
  each hop against the bytes on disk in the three failing schedules.
  Keep direct Paxos independent of the ring.
- `lean/QuorumKit/Raft/` holds executable rules and their local proofs.
  Start at `Raft/Replica.lean`. Keep a rule and its immediate lemmas together.
- `Raft/History/` models executions and proves properties across steps.
  Only the proof can see the history. Keep the native import graph free of
  history modules and specifications.
- `api/c/` owns the Lean runtime. ABD, Paxos and Raft have separate headers
  and targets. `api/c/src/abd/register.c` checks individual batches.
  `api/c/src/abd/handle.c` keeps a whole register step alive. Save its image
  before `quorumkit_abd_release`. Run `abd_peer` to cut a one-door write
  before and after publication. `api/cpp/core/` wraps the Raft C API.
- `api/python/src/quorumkit/abd/_rules.py` calls the register rules through
  `ctypes`. Check integers before conversion and cap reply iterators.
  `abd/_simulation.py` gives each door one disk. After a timeout, wait on
  `pending` to keep the same request. Follow `api/python/examples/doors.py`
  through Alice's two crashes. Share the codecs and the `with` block checks
  with Raft. Set `QUORUMKIT_NATIVE` to the absolute library path. Run
  `api/python/test.sh` with the installed library directory to check the
  wheel in isolation.
- `api/python/src/quorumkit/abd/_register.py` locks a store for one peer.
  Run `api/python/examples/reopen.py` to lose contact with the disk
  after saving Steve. A `SaveError` stops the peer. Keep the cause so
  the caller can tell a disk failure from a refusal. Use `_session.py`
  for native handle ownership and the opening thread check.
- `api/cpp/src/abd/register.cpp` holds the store lease and publishes the image
  from `ABD.Native.frame`. Keep the client, server and records in Lean.
  Map the released step to typed C++ packets and results. `Busy` and
  `NotWriter` leave the peer open. `api/cpp/src/abd/simulation.cpp` runs
  those same peers on in-memory disks. Run `abd_simulation` to lose Alice's
  receipt, restart a reader and race two writers. Match each call to the
  group and the request number from the driver. `abd_callers` checks
  the names that reach callers after a crash. Keep tags and driver
  request numbers out of that history.
- `api/rust/src/abd/simulation.rs` lends the simulation to each `wait`. Drop
  the borrow after decoding the answer. `api/rust/examples/doors.rs`
  loses the writer's receipt. Keep the original `Write` with the error
  so a caller can wait again. Raft and ABD share `quorumkit::Codec`.
- `api/rust/src/abd/register.rs` borrows a store for one peer. Take the
  handle out before calling `Store::save`. A panic must close the peer.
  Follow `api/rust/examples/reopen.rs` to see which name survived. Keep
  packet bytes alive after the register closes.
- `api/rust/src/abd.rs` passes slices to the ABD C API. Keep unsafe calls
  private and document the lifetime of each pointer. Run `api/rust/test.sh`
  with the installed library directory. It builds `api/rust/examples/sign.rs`
  from the packaged crate in a separate Cargo project.
- Java's `internal.AtomicFile` syncs a sibling file, renames it and syncs
  the directory. Sync the directory again on recovery in case a process
  died after rename. `internal.FileLease` locks a separate file across image
  replacements. Use these helpers for register and one-slot drawing files.
- `api/cpp/src/paxos/host.hpp` gives the Paxos drivers a store lease
  and a stop rule after a failed step. Ask Lean for the next ballot
  before changing state. On exhaustion the voter can still reply.
  `api/cpp/src/paxos/` owns the fixed group and direct Paxos journal.
  `group.cpp` checks the counts or named sets once at open. Match the
  whole policy in `record_header.hpp`, including on a checkpoint page.
  `paxos_grid` reopens E after the drawing and checks both ways to recover it.
  `records.cpp` packs a checkpoint, promise and suffix into one generation.
  Check the independent byte fixture in `tests/cpp/paxos/generation.cpp`.
  `batch.cpp` replays promises and consecutive votes from that base.
  Use `CheckVote` for both live and recovered entries. Run `paxos_batch`
  to cut a takeover at each byte and fill every slot with a 1 KiB command.
  `journal.cpp` publishes the base and segment under one name, `current`.
  Sync the directory on open and after rename. Reuse a file name only
  after the other side is durable. `paxos_journal` checks a torn tail,
  missing files and a second owner. Share the lock and file helpers in
  `api/cpp/src/storage/file.hpp` with braft.
  `paxos_power` builds the same directory owner with the calls in
  `tests/support/journal/` in scope. Check each new write or sync in
  `tests/cpp/paxos/power.cpp`. Run `paxos_rollback` against the installed
  SDK to see two corrections take slot one after a lost publication.
  `benchmarks/paxos_disk.cpp` uses the same calls to measure writes,
  syncs and restart reads. Build the fixture with `head.hpp`. Keep the
  expected sizes independent of the encoder.
  `log.cpp` takes the disk after a promise or vote. Use `paxos_log` to
  check the record size and the first vote after a full segment. The
  simulator reads each batch again in `tests/simulation/paxos/reference.hpp`
  without calling the driver codecs or Lean checks.
  `transfer.cpp` pins the promised checkpoint and checks each page against
  its source, ballot, generation and offset. `pages.hpp` pins long vote
  tables at the same promise. Finish every row before selecting a slot.
  `Driver::SaveCheckpoint` closes a delivered prefix. Follow `Collect`
  through `ReceiveTransfer` to `Lead` before changing takeover.
  A follower uses `CatchUp` to ask for a gap. A leader can offer its
  checkpoint. Only a preparing peer can call `Lead` after a download.
  Restore `Step.restored` before applying `Step.ready`. Compare
  `tests/cpp/paxos/compact.cpp` and `tests/cpp/paxos/catch_up.cpp`.
  `LastOpenSlot` caps each live suffix at 65,536 absolute slots above
  the local cut. Run `paxos_windows --long` to miss three windows,
  lose a checkpoint source and recover every receipt.
  `SendMissing` visits the slots still waiting for replies. Keep vote
  replies separate from news that a decision arrived. Run `paxos_progress`
  to check both limits on a retry and catch up after losing every decision.
  `Driver::Create` saves a new peer's identity. `Driver::Reopen` checks
  the base and every published batch. A driver borrows the journal until
  close. Append promises and votes. Start a new base at checkpoint or
  rotation. Use the published sequence when pinning a copy.
  Match a fresh read by group, slot and original ballot. Apply through
  the matching marker before returning the state. See `tests/cpp/paxos/read.cpp`.
  `paxos_holes` races Shirley in slot 1 against C's prepare. Compare
  the prefixes before and after B restarts with `RestartBehindAHole`
  in `tests/cpp/paxos/driver_smoke.cpp`. Keep an empty command distinct
  from a no-op.
- `api/rust/examples/fees.rs` records two fees across a Raft election.
  Keep the native handle in `api/rust/src/raft/native.rs`. Borrow the
  simulator through each command slice. A panic during application
  must drop the handle. Check the next read in `api/rust/tests/raft.rs`
  and the installed crate with `api/rust/test.sh`.
  For a live voter, enable `raft-peer` and follow `Peer::run` in
  `api/rust/src/raft/peer.rs`. Keep each entry borrowed until the
  application returns. Move owned packets and tickets to the transport.
  `api/rust/tests/peer.rs` restarts B between the save and the commit.
  `peer/native/membership.rs` copies the applied voter lists. Check
  the promotion receipt after a snapshot moves the configuration index.
- `tests/interop/raft/etcd/test.sh` runs one stock etcd voter. Follow its log
  through `Replay.lean`. Check the election and commit against the saved
  term, vote and commit index. Give etcd the same old database in both
  [recovery runs](website/docs/how-to/build-and-test.md#recover-a-stock-etcd-log).
  Keep the Go module in this test directory.
- `api/cpp/src/raft/` owns Raft elections, replication, storage and snapshots.
  `ReadDuringPromotion` in `driver_reads_cpp` reads the joint list with
  the final list already on disk. Follow `BeginMembershipRead` through
  `driver_reads.cpp` and `Raft/History/Read/MembershipRead.lean`. Keep the
  applied lists separate from the leader's local catch-up target.
  `driver_guard_cpp` races two approvals in the same term. Pass the saved
  group, term, configuration index and voters to `ChangeVoters`. Run
  `checkChange` and reserve the change in one event. Follow the index
  through a snapshot in `Raft/History/Membership/Admission.lean`.
  `ConfigurationView::CanLose` checks a proposed list against possible
  outages. Keep it separate from actual votes. Follow `native_can_lose`
  in `Raft/History/Membership/QuorumMargin.lean`. Run `vote_c` to try
  every outage on four peers and `election_cpp` to replace C with D.
  Run `api/python/examples/outages.py` and `api/rust/examples/outages.rs`
  with the default SDK. Assign one number per name across both lists
  and pass the numbers to `quorumkit_raft_can_lose` in one call.
  `simulation/schedule.cpp` runs those drivers on one virtual clock.
  ABD and Raft share packet timing in `api/cpp/src/simulation/network.hpp`.
  Keep the election and network seeds separate. Deliver tied packets in
  send order, including packets from a peer that has since crashed.
  Follow `quorumkit_raft_sim_submit` through `quorumkit_raft_sim_pending`
  and `quorumkit_raft_sim_finish`. Run `raft_install` to crash a voter
  before and after it publishes a snapshot.
  Apply each command to the named voter outside the native call. Run
  `raft_simulation` to lose the leader between two edits. Check the replay
  and the late edit in `tests/c/raft/simulation.c`.
  Share the byte reader in `api/cpp/src/bytes/` when the wire formats agree.
  `peer/endpoint.cpp` opens one voter over the braft log. Take the sender
  from the transport. Match the peer and call number before using a reply.
  Drain application updates before sending requests. Run `raft_endpoint`
  to restart B after it saves an edit and before it learns the commit.
  `peer/peer.cpp` exposes that endpoint as `QuorumKit::RaftPeer` in
  the braft build. Keep the call ticket on the sender. Use `raft_peer_c`
  to try a stale ticket after reopen and fail a snapshot publication.
  Check the installed ABI against `api/c/raft-peer-abi.txt`.
  `peer/membership.cpp` tracks one read and one change per open voter.
  Check the final entry after each event. A snapshot can move its index
  before the caller asks for the receipt. Run `Resize` in `raft_peer_c`
  to start a second attempt as the first learner times out.
  C++ callers use `raft::Peer` in `<quorumkit/raft/peer.hpp>`. Keep the
  voter on its opening thread. `Drain` applies entries before `Receive`
  returns a reply. Run `raft_peer_cpp` to break B's sign during apply,
  reopen its directory and try the same heartbeat again.
  With `QUORUMKIT_BUILD_TRANSPORT=ON`, `peer/link.cpp` pairs each
  TLS call with a Raft ticket. Wait for a packet, sample the clock
  again and run one step. Send the reply only when the host asks
  for the effect after the last update. Check `raft_tls` with C down
  and B restarting from a snapshot.
- `api/python/examples/fees.py` replays both fees after the election. Keep
  `api/python/src/quorumkit/raft.py` focused on the caller. Each voter
  runs the same rule on its own state after the native call. Stop the group
  if an application error or interruption cuts replay short. Match the
  receipt by voter and position. Test with `api/python/test.sh` against
  the installed SDK.
  For a live voter, follow `raft.Peer` in `_live.py` through
  `quorumkit_raft_peer_next`. Copy each request before the next event.
  Call the application before releasing a reply. Use `tests/test_peer.py`
  to deliver B's old answer after A reopens. Run `test_grow_to_four_and_shrink_to_one`
  to see why two votes cannot remove D from a group of four.
- Show the three commands that start the voters in each language guide.
  Use `tests/interop/raft/voters.py` only in tests. It gives each voter
  a key and a separate log. After printing the local sign, keep serving until
  the run file goes away. Check the guides against a moved SDK with
  both braft and TLS. Pass the installed Java SDK and the `tests/install`
  build directory to `tests/interop/raft/test.sh` for all ten groups
  of three languages. Then `grow.py` puts each language in charge of
  adding four voters and removing them again. Match each receipt to
  the final entry. Keep the disk check in `records.py` independent of
  the SDK. Reopen the last voter in a different language.
- `compat/braft/` owns braft formats and peer behavior. `api/java/native/`
  connects the Java FFM client to the driver. Reuse the codecs and stores.
  `api/java/native/ffi/` owns the reply buffer contract. Each protocol decodes
  its own events. Keep application code outside the native call.
- `org.quorumkit.machine` holds Java codecs and the application rule.
  `org.quorumkit.abd` uses the codec for one register value. Stage the image
  in `api/java/native/abd/` and save it from Java before releasing the step.
  `abd.Service` owns a live register's thread, packet queue and retry timer.
  Keep user codecs on the caller's side of `abd.Client`. Test cancellation
  both in the queue and during the first disk write.
  `org.quorumkit.raft` and `org.quorumkit.paxos` run the rule on their own logs.
  `raft.Leadership.readMembership` returns the applied voters from the
  native read. Keep the saved view with `addVoterIfCurrent` and
  `removeVoterIfCurrent`. Run `raft.MembershipTest` to put the final list
  on disk while the reader still needs both sides of the joint entry.
  Issue a voter change receipt for the final applied entry of that call.
  Run `raft.VoterRaceTest` to expire one attempt and admit another for
  the same learner in one driver event.
  `raft.Voters` numbers the peers on both lists together. Pass those
  numbers to `quorumkit_raft_can_lose` in one call. Run `VotersTest`
  with two different names that share the same Java hash code.
  `raft.SimulatedNetwork` runs several groups on one `Timeline`. The C++
  clock in `api/cpp/src/raft/simulation/timeline.cpp` orders tickets and
  checks links at send and delivery. Java looks up each receiver at
  delivery. Keep delays separate from election seeds. Run
  `SimulatedNetworkTest` to replay the Java delays and cut the return path in
  one group and restart a peer with a packet still on the wire.
  `paxos.PaxosGroup` opens the same log with `Paxos` counts or `VotingSets`.
  Check `paxos.Header` against `api/cpp/src/paxos/group.cpp` and the native
  bridge. `VotingSetsTest` lets a column record a fee and stalls a takeover.
  `paxos.Replica` uses the machine's state codec for checkpoint groups.
  `Journal.directory` opens the C++ directory owner and writer lock.
  For `Journal.Storage`, pass every update from `api/java/native/paxos/journal.hpp`
  to Java in order. Finish all saves before restoring the till or applying
  the suffix. Run `JournalPublicationTest` and `paxos.ExchangeTest`.
  `JournalBridgeTest` counts the request and reply bytes for a directory
  and a Java store. Keep the checkpoint off the path of a new vote.
  `paxos.fast.Replica` opens a fast round for direct proposals.
  Follow the fourth matching vote from C++ to Java in `paxos.ExchangeTest`.
  `FastPaxosTest` cuts power before and after Java saves a winning vote.
  `paxos.ring.Replica` drives one unicast drawing. Both drawing bridges
  stage the last image in `api/java/native/paxos/staging.hpp`. Follow the
  disk lease and save in `paxos.internal.DrawingHost` before handing a
  packet to the next voter. `paxos.ExchangeTest` reopens the
  terminal voter in C++ and passes its announcement back to Java.
  `paxos.Service` prepares on demand. A request can leave the queue until
  the owner admits it for a slot. Match the applied slot and command bytes
  before completing the call. Check the exact ticket for a fresh read.
  `paxos.Inbox` alternates slot and recovery traffic. Check the queue
  choice in `InboxTest` when changing a wire header or packet kind.
  Keep the native decoder responsible for admitting every packet.
  Coordination uses Raft. `PackageTest` checks compiled dependencies.
- `api/java/examples/org/quorumkit/registry/Checkout.java` borrows a board, a fee
  book and a printer. Pass one deadline through all three. Keep protocol imports
  in `Cashiers.java` and check both providers in `CheckoutTest`.
- `Placement.java` in the same package plans a drain or repair from saved
  host and group records. Keep probe reports out of Raft. Run `PlacementTest`
  to see who gets the last spare and which groups have to wait.
  `RaftFleet.java` asks each leader for the applied voters. Share one
  deadline across discovery and reads. Keep the original answer with
  each move. Run `RaftFleetTest` with a stalled group and a late probe.
  `Approval.java` names one move and checks both joint changes with
  `raft.Voters`. `SpareSlots.java` reserves one slot for that move.
  Run `SpareSlotsTest` with two plans that want D's last disk.
  `LearnerDisk.java` records the move before starting D. Check the label
  on restart and reopen the same store. `LocalRoutes.java` gives each
  replica a private link in one JVM. Run `LearnerDiskTest` to restart D
  before and after promotion and try a disk from another group.
  `VoterMove.java` checks the four voters against the receipt for adding
  D. Take a fresh reading after a handoff. Run `VoterMoveTest` to race
  both changes with another operator and lose each reply in turn.
  `FleetRun.java` splits the time left among the approved groups. Run
  `FleetRunTest` to stall inventory and check the other two receipts.
  `ApprovedPlan.java` saves the plan and the operator's choices. Keep
  its key on a separate ticket. Run `ApprovedPlanTest` to swap two
  files with the same plan name and generation.
  `MoveJournal.java` syncs the next stage and the last voter receipt
  before another call. Run `MoveJournalTest` to cut every record and
  lose the reply to a promotion. Keep D running after a lost reply.
  `MoveReview.java` compares the journal with a fresh membership read.
  Run `MoveReviewTest` to lose the leader during each joint change.
  Leave the change to Raft. Never repeat a call on a missing receipt.
  Run `FleetRestartTest` to stop the controller between two groups
  and on both sides of each write during the ledger repair.
  Check all three histories after the printer gets its quorum back.
- `org.quorumkit.transport.Transport` routes opaque packets to numbered peers.
  Give every group a unique name. The transport authenticates the sender.
  Each protocol owns its wire format, admission checks and retry timer.
  With `-Ptransport=true`, `Tls` opens a listener per registration.
  `TlsLoop` owns the native handle. Queue sends and replies, wake the
  owner and detach the handle before close. Run `TlsTest` to restart a
  caller with two replies in flight. Run `./test-guide.sh` for Raft.
  Add `-Pswim=true` to the build to [reuse C's port](website/docs/java/reuse-port.md).
  In `AddressTest`, queue the authenticated sender with the packet.
  Follow C's vote and snapshot through `PermitCount` after the move.
- `org.quorumkit.internal.PacketSchedule` orders simulated packets for
  ABD and Paxos. Give each group a clock and a delay stream. Leave disk
  state, retries and the meaning of a receipt with the protocol.
  Run `registry.HintTest` to put a till and a sign on the same links.
  `raft.ProbeClock` puts test events on the voters' timeline. `ProbeLinks`
  gives a suspect route five extra milliseconds per packet. Repeated
  misses share one 100 ms window. Check both trips of the read and
  the votes behind each fee.
  With `-Pswim=true`, `registry.ProbeNetwork` runs one detector per desk.
  Keep its packet queue and rate limits separate from the voters.
  Run `registry.ProbeTest` to fill the queue during a Raft write and
  compare the printer's receipt and restart time with a quiet run.
  `registry.ProbeLog` counts each observer's own missed probes. Start a new
  log when the roster changes. Run `registry.ProbeFleetTest` to cut power
  to three voters and let C answer during a move. Check the [power cut
  trace](website/docs/java/power-cut.md) with `./test-guide.sh`.
  `registry.PrinterDirectory` matches each warning to a registration's
  creation version in one tree. Run `registry.ProbePrinterTest` to share
  an address and follow Alice's lock through a Raft election.

## Require hybrid post-quantum cryptography

What if someone records today's traffic and reads it years from now?
For peer connections use TLS 1.3 with `X25519MLKEM768`. Allow
`SecP384r1MLKEM1024` for deployments that need the larger parameter set.
Use the [RFC 10024](https://www.rfc-editor.org/rfc/rfc10024) groups.
Exclude P-256, including `SecP256r1MLKEM768`, from the project profile.

Configure only the allowed groups. Check what the peers negotiated before
sending application data. Apply the same rule on reconnect and resumption.
Refuse classical fallback, PSK-only resumption and early data. Keep TLS
libraries patched. See the OpenSSL advisories on [group selection][groups]
and [Suite B][suite-b]. Test both allowed groups and a peer with no match.

The host owns the transport. Authenticate both peers, check their identities
against the roster and require post-quantum protection through the trust
chain. Prefer hybrid authentication. Preserve stock braft packets and disk
formats. Protect the connection outside the adapter.

`QuorumKit::Transport` lives in `api/cpp/src/transport/`. Enable it with
`-DQUORUMKIT_BUILD_TRANSPORT=ON`. Pin one self-signed ML-DSA-65 certificate
per route. Verify both names, group and call on the stream. Run
`transport_c` to try a late reply, a stalled peer and a canceled call.
`tests/interop/transport.py` checks the wire bytes with an OpenSSL client.
Check `installed_transport_abi` after moving the SDK.

Alice checks her receipt offline. BPCon requires **both** Ed25519 and
[ML-DSA-65][signatures]. Bind both keys to one voter and
check both signatures on the same versioned statement, including the
roster, message kind and voter. Reject either key repeated across seats,
a missing or invalid signature, an old format or an unavailable provider.
Test each refusal and check the same fixtures across languages.

Run `go run fixture.go` in `tests/c/bpcon/` with Go 1.27 or later to
rebuild `caption.keys`, `caption.votes` and `fixture.h`. Check the ordered SHA3-512 key
fingerprints and both signatures in `bpcon_pair` with OpenSSL 3.5 or
later and in `SignaturePairTest` with JDK 25. `bpcon_c` must reject
the single-signature receipt in `fixture.h`.

Use maintained libraries. Keep signing keys with the host and separate
keys by purpose. Never deploy example keys. Check sizes before allocation.
Keep disk checksums out of authentication decisions.

[groups]: https://openssl-library.org/news/secadv/20260313.txt
[suite-b]: https://openssl-library.org/news/secadv/20261117.txt
[signatures]: https://csrc.nist.gov/pubs/fips/204/final

## Write for the next reader

Use the direct style of the Linux kernel mailing list (LKML) in all prose.
Use concrete names and everyday words. Vary the sentence length so the
reader can follow the thought in one pass. Cut filler and explain unfamiliar
terms. Avoid contrast constructions, em dashes and semicolons. Avoid
words like “supplies”, “explicit”, “retained” and “bounded”. Name the
thing a reader can check, such as a saved vote or a signed certificate.
Describe the code as it runs today. Cut adjectives that add no information.
For example, say how a reader rebuilds a disk from the delivery log.

Keep the code simple. Give each function one job the reader can understand,
test and maintain. Separate logical paragraphs of code with a blank line.

Read the prose from start to finish. Give each paragraph one idea. Lead
with something the reader knows and use it to explain the next step.
Read it aloud and smooth out any jumps. This applies to comments, guides,
API docs, commits and pull requests.

Write code in every language like a textbook. Start a substantial module
with the question it answers. Give the reader a small example and a
prediction to check. Arrange the code so the reader can follow the answer.
Cite the paper, section or figure for a protocol rule.

State the fault model, voter assumptions and clock assumptions. Keep safety
and progress claims separate. Use the [proof guide](website/docs/raft/raft-proof-guide.md)
to find related results.

Use the National Goose Registry for running examples. Treat each incident
as routine work. Give the reader a result to predict. Delay a message or
cut the power, then run the example and check the output. Explain which
rule accounts for it. See the [website guide](website/README.md#the-national-goose-registry)
for the recurring examples and [navigation](website/README.md).

Give the computer a job. Show what the person waiting for it sees.
For example, Alice shuts down the north office computer before it can
send Bob a reply. Bob still needs to know whether his correction went
through. Use a label like `A` when it helps the reader follow a trace.

## Examples

Show the commands a reader can run in a fresh shell. Name the working
folder, tools, input files and expected output. Use the compiler, runtime
and public APIs directly. Keep test launchers and private fixtures out of
examples. Show how each process starts, communicates and stops. Point out
which files survive a restart and how to clean up.

Keep the step the example teaches in view. If a helper sets up a clock,
disk or network, show what it does and where its inputs come from. Explain
any default that changes the result. Run the commands as printed. Check
that the result follows from the steps the reader can see.

## Terminology

Use [standard terms](website/docs/storage/terms.md) for the rules and
observations. Give each identifier a scope and each counter a unit.
State whether an offset includes the record at that position. Name a
model by the property or algorithm it covers. Keep application logic
in examples and product-specific names in compatibility code. Use
synthetic inputs for examples.

Name what each side sends or saves. A replica acknowledges a write. The
leader commits it. The service saves the result and replies to the client.
A retry can recover the saved result if the reply gets lost. In Raft,
identify the group and the log position (term and index) a caller needs.

## Inline comments

Review every change for places where a reader would have to stop and work
out why the code is correct. Add a short comment next to each such step in
any language. Explain the invariant, the assumption or the failure the code
prevents. For example, say why a save must finish before a reply can leave
or which call ends a buffer's lifetime. Keep comments in sync with the code.

Take extra care with Lean. Give a long proof a short outline. Use `--`
comments inside the proof to explain the key steps. Say where a witness
comes from, why the induction needs a stronger claim or how a hypothesis
rules out a case. When a tactic such as `simp` or `omega` hides the main
argument, explain the fact that makes it work. Use a small example for a
subtle edge case. Leave routine steps to the code.

## Code style

Follow the [Google style guides](https://google.github.io/styleguide/) where
one covers the language. Use the repository's `.clang-format` for C and C++
and Spotless with google-java-format for Java. Follow nearby Lean proofs
for naming, indentation and tactic layout.

For shell scripts, follow the [Google Shell Style Guide](https://google.github.io/styleguide/shellguide.html).
Use Bash, two spaces per level and local variables inside functions. Quote
expansions and run ShellCheck.

- Start each file with a short comment that says what it does.
- Give every library function a header comment. In scripts, add a header
  unless the function is short and obvious. Describe its purpose. Include
  `Globals:`, `Arguments:`, `Outputs:` and `Returns:` as they apply. Explain
  unusual exit codes and any steps a reader might find surprising.
- Group functions below the shell options, imports and constants. A script
  with helpers defines `main` last and ends with `main "$@"`. A short
  script that runs straight through can omit `main`.

Keep example metrics at most three levels deep. Use PascalCase, as in
`ExampleApplication.QuorumKit.RaftTerm`. Use stable dimensions such as
`Peer` to compare replicas. Record changing quantities such as terms and
log indexes as values. Keep request IDs and payloads out of telemetry.
Share names only for the same event, unit and outcome rules. Follow
`CheckoutMetrics` in the Java and C++ examples for `Calls` and `CallDuration`.
Count one result per call. An interrupted write after admission has
outcome `Unknown`. Keep the recording on the caller's thread. Compare
both readers with [the same predictions](api/cpp/examples/observability/calls.txt).
Keep OpenTelemetry in the examples. Give each Raft chart a stable peer
alias. Copy one view per sample and subtract unsigned log positions
before fitting the lag on the chart. Check [the same four gauges](api/cpp/examples/observability/raft.txt)
in `observe_indexes` and `RegistryTelemetryTest`. Run `observe_groups`
with two voters named `a`. Check both charts through a restart.
Count waiting packets in each Paxos input queue from one view.
After closing a gauge, check the next collection for stale points.

Count one packet per destination at the transport and one save per
store call. See [the retry trace](api/cpp/examples/observability/README.md#did-b-write-the-vote-twice).
Copy sizes and times into a small batch. Keep the exporter off the
owner thread. Check the same packets, saves and receipts with the
reporter stalled and with observation off. Run `observe_cost` to
check that 100 Paxos groups share six lines. Check the traffic and
save counts. Report timings separately for the caller and reporter.

## Commits and pull requests

Keep each commit focused, buildable and easy to review. Give it a short
subject that names the change. Use the body for the reason and any history
the reviewer needs. Keep PRs just as direct. Skip routine test notes in
both. Mention a test when it explains the bug, a risk or a gap in coverage.

## Check your work

Run commands from the repository root unless a command changes directory.

- Run `ctest --test-dir .lake/build/smoke-cmake -V -R '^abd_'` for the
  register histories after `./test.sh`. Keep `tests/simulation/abd/history.hpp`
  independent of protocol tags. State the limits of each finite model and
  check that weakening a rule produces the expected failure.
- Build each protocol's history, for example `lake build QuorumKit.ABD.History`.
  A history can use its own rules, specifications and shared mathematics.
  `lake build HistoryTests` checks the scenarios.
- `./test.sh` builds the native archive, replays the proofs, audits imports
  and axioms, runs the Lean examples and tests the C ABI and C++ driver.
- Save a schedule with `.lake/build/smoke-cmake/paxos_simulation 42 --record drawing.replay`.
  Run the same binary with `--replay drawing.replay --trace`. Each run starts
  with empty disks and checks every packet, disk image and event. Use only
  synthetic commands. The file includes all the bytes. Follow the five
  count policies and the grid in `tests/simulation/paxos/simulation.cpp`.
  `reference.hpp` reads both headers. `Oracle::Sent` checks each ballot
  packet against the saves before the network can drop it. Count remote
  replies in `Oracle::Received`. Keep the voters on disk separate from
  the voters the owner has heard from. Try `SendBeforeSaving` in
  `paxos_oracle` with two copies of B's reply.
- Run `paxos_fast` to race two names against a three-voter prepare.
  The model tries every pair of missing votes and checks both decisions
  against the saves. Two weaker rules must each choose two captions.
  `paxos_fast_replay` reads native disk images and packets on its own.
  It starts a classic prepare after losing every fast vote report.
- For storage, transport or driver work, build with
  `cmake -S . -B build -DQUORUMKIT_BUILD_BRAFT_COMPAT=ON`, then run
  `cmake --build build --parallel` and
  `ctest --test-dir build --output-on-failure -L simulation`.
  Check crash recovery, sanitizer jobs and stock braft interoperability.
- For packaging, [move the installed SDK](website/docs/how-to/package.md)
  and link a fresh consumer. Check the overlay in `ports/`.
  Run `./tests/interop/abd/test.sh "$sdk"` with the moved Java SDK.
  Keep the packet and disk checks in `handoff.py` independent of the
  five callers. Each host leaves one packet for the next host.
- With JDK 25, run `cd api/java && ./gradlew build && ./test-guide.sh`.
  Use named imports in code and examples. Keep versions in
  `api/java/gradle/libs.versions.toml`. Check exceptions in
  `api/java/gradle/quality.gradle`.
- Run `cd website && node --test scripts/benchmarks.test.mjs && npm run build`.
  Check rendered pages and source links against the checkout.

Give each protocol its own imports, headers, symbols and package names.
Keep the braft API, packet bytes and disk formats compatible with stock
braft. Test recovery in both directions. Preserve theorem statements and
assumptions during moves. Keep behavior changes in separate commits.
Update links and callers in the commit that moves the code.
