# Read tomorrow's docs today

From `website/`, with Node.js 22 or newer:

```sh
npm ci
npm run build
npm run serve
```

Edit `docs/` for the library or [the adapter pages](../compat/braft/docs/)
for braft. Put each new page on one path in `sidebars.js` or
`braft-sidebars.js`. Order pages by what the reader needs to do next.
Both trees end up in `site-build/`. The build checks links between pages
and GitHub links into this checkout. Link to the Lean file that explains
the rule. A file that only imports its replacement fails the check.

Give each language one starting page in [Language APIs](docs/api/index.md).
Start with setup, one local Raft example and a second example with a
process per voter. Show how to run each program and what to expect.
Link from the language README. Keep build steps here on the site.
Use [RaftSdk.mdx](src/components/RaftSdk.mdx) for the shared native setup.

Show the same input, operation and result in each language. Write out the
commands for the reader. Start each voter with its own command. Show where
its log and keys go. Use [VoterKeys.mdx](src/components/VoterKeys.mdx) and
[StopVoters.mdx](src/components/StopVoters.mdx) for the setup and shutdown
steps. See [Examples](../AGENTS.md#examples) for the review checklist.

Choose one home for the rest of the lesson:

- [Protocol guides](docs/guides.md) cover implementations. Open each
  protocol and variant with its name, what it does and when to use it.
  Explain the rule and try one decision at the Registry. Put language
  walkthroughs under Examples and the argument behind the decision under
  Proofs. Link back to the language page for setup.
- Keep a recipe with the protocol it uses. For example, put fencing under
  Raft and the Paxos retry under Paxos. Use [Combining protocols](docs/recipes/combining-protocols.md)
  for examples that use more than one protocol.
- [Build and test](docs/how-to/build-and-test.md) covers the toolchain,
  failure tests, benchmarks and packaging.
- [Compare protocols](docs/protocols/index.md) covers the papers. Link
  to a runnable guide when QuorumKit implements the rule.

Keep published URLs and anchors working. The navigation bar follows the
sidebar. Use an absolute `slug: /path` to keep a published route when
moving a file. If a heading changes, keep its old ID in a `span`
just above the new heading. A bookmark still opens the right paragraph.
Link to the new heading from the other guides so the link a reader
copies from the heading works there too. `npm run build` checks that
every page has one home.

## The National Goose Registry

Give the reader a small job with a clear result. Here's one for the
first Raft program:

> Dave has asked the National Goose Registry to correct file 1042.
> He inspected the goose. His name belongs in the next box.
>
> Alice changes the name from Dave to Steve. Can the same call tell
> her what to put in the box marked “Previous name”?

The program changes one string. Show where it gets the old name and
where it keeps the new one. Now lose the leader. Can the one computer
that still lists Dave as a goose win the election?

Keep these details straight when you pick up a case:

- Alice runs the north office and Bob runs the south office. Each has a
  client ID. Carol files applications. Dave inspects geese. A, B and C
  are computers. A can lose power while Alice is still on the phone.
- Goose 1042 is Steve. Goose 1043 is Shirley. Goose 1046 is also Steve.
  A registration number identifies a file. A name can change.
- For a dishonest signer, use Mallory. State which faults the protocol
  allows. Give the reader the same information the caller has.

Start each page with enough detail to follow it on its own. Treat the
incident as routine. Let the reader make a decision, then show what the
computer did. Read the passage aloud. When the result raises another
question, use it to lead into the next step.

If the answer depends on when a message crosses a link, a short
`mermaid` block can help. Follow [Bob's write-back](docs/abd/index.md)
from one board to the next. Explain the result in the text too. Use a
table for values the reader can compare at a glance. Check diagrams on
a phone as well as a wide screen.

## Preview the benchmark charts

The site builds without measurements. To preview real data, download a
`native-benchmarks` artifact from a `master` run. Before building, run:

```sh
node --test scripts/benchmarks.test.mjs
node scripts/benchmarks.mjs /path/to/history.json
```

This combines the artifact with the published history. Restore
`static/benchmarks.json` after previewing. CI generates it on each
`master` deployment. A manual deployment keeps the published data.

## Check the language guides

The [installed SDK tests](docs/how-to/package.md) build the C and C++
examples. They compare the code and output with the guides. An SDK built
with `QUORUMKIT_BUILD_BRAFT_COMPAT=ON` and `QUORUMKIT_BUILD_TRANSPORT=ON`
adds both three-process runs. The [test launcher](../tests/interop/raft/voters.py)
uses Python 3.11 or newer and the `openssl` command from OpenSSL 3.5 or
newer. Readers run the three commands directly. Install
[uv](https://docs.astral.sh/uv/getting-started/installation/) to build the
wheel and run pytest. From the repository root, run
`./api/python/test.sh build/sdk/lib` and
`./api/rust/test.sh build/sdk/lib` with the SDK from either guide.
Both scripts use `tests/install/guide.sh` to match each program to its
source and expected output. They run the examples from the packaged
wheel and crate. An SDK built with `QUORUMKIT_BUILD_SWIM=ON` adds
the printer probes in [Python](docs/swim/python.md) and [Rust](docs/swim/rust.md).

### Run the Java guide

With the [Java build tools](docs/java/first-order.md#open-for-business)
and the [TLS tools](docs/java/first-order.md#three-voters-in-separate-processes),
run `cd ../api/java && ./gradlew build -Ptransport=true && ./test-guide.sh`
from `website/`. The script pairs `java` and `text` blocks in page order.
Add a check for each new program. With TLS enabled, `check_processes` runs
the second program in three JVMs and checks all three local reads.
Add `-Pswim=true` to the Gradle build to check the [Java probe](docs/java/probe.md)
and the [printer directory](docs/java/printer-directory.md).
The script uses Python 3 to compare the [power cut trace](docs/java/power-cut.md)
with the `shadedTest` report. With both SWIM and TLS enabled it also
checks [the replies on C's old port](docs/java/reuse-port.md).

To mix the five languages, [move the Java SDK](docs/how-to/package.md#will-the-java-bridge-find-the-driver)
with TLS enabled. Build `peer_c` and `peer_cpp` from `tests/install`
against that SDK. From the repository root, run
`./tests/interop/raft/test.sh "$sdk" "$consumer"` with the SDK directory
and the consumer build directory. The script runs all ten groups of
three languages. Then each language leads a group from one voter to
five and back to one. Keep the Java test classes from the Gradle build.

## Add a page

What question would you type into a search box to find this page?
Use it to open the first example. Give readers a chance to guess what
happens before you walk them through the answer.

Then read two paragraphs at a time. Suppose the first one ends with B
sending a vote. Why does the next one talk about disk sync? Pull the
plug on B between the two. Now the reader has a reason to care about
that write.
