---
sidebar_label: Rust
description: Run one Raft voter in a Rust simulation and three voters in separate processes with their own logs.
---

import RaftSdk from '@site/src/components/RaftSdk.mdx'
import VoterKeys from '@site/src/components/VoterKeys.mdx'
import StopVoters from '@site/src/components/StopVoters.mdx'

# Rust: Correct a Registry entry with Raft

The National Goose Registry lists Dave as goose 1042. Dave inspected
the goose. His name belongs in the next box.

Alice changes the name from Dave to Steve. Can the same call tell
her what to put in the box marked “Previous name”?

<span id="run-the-shop" />

## Getting started

<RaftSdk />

Use Rust 1.85 or newer. Build the crate and SDK from the same checkout.
Keep the libraries together. Tell the linker and loader where to find
them. Run the rest of the commands in this shell at the repository root:

```sh
export LIBRARY_PATH="$PWD/build/sdk/lib"
if [[ $(uname) == Darwin ]]; then
  export DYLD_LIBRARY_PATH="$LIBRARY_PATH"
else
  export LD_LIBRARY_PATH="$LIBRARY_PATH"
fi
```

## One voter on one machine

[one.rs][one] gives one voter a log in memory and a virtual clock.
The voter owns the `String` on the sign. When `mem::replace` moves
Steve onto the sign, where does Dave go?

```rust
//! Which name did Alice replace on file 1042?

use quorumkit::raft::{Error, Simulation};
use std::mem;

fn main() -> Result<(), Error> {
    let mut registry = Simulation::seeded(1, 42, String::from("Dave"), mem::replace)?;
    let mut leader = registry.wait_for_leader()?;

    let reply = leader.submit("Steve")?;
    println!("Before: {}", reply.result);
    println!("After: {}", leader.read_with_quorum()?);
    Ok(())
}
```

```sh
cargo run --quiet --manifest-path api/rust/Cargo.toml --example one
```

```text
Before: Dave
After: Steve
```

One voter can elect itself and commit the correction. By the time
`submit` returns, the leader has applied the change and moved the old
name into `reply.result`. Alice can write Dave in the box. The read
borrows the new name, Steve.

## Three voters in separate processes

Each voter gets a sign, a private log and a copy of [peer.rs][peer].
Only the leader proposes the correction. When can the others put
Steve on their signs?

The thread that owns the voter waits in `step` for a message or a Raft
timer. When the voter has a command to apply, `apply` borrows it for
one call and copies the name onto the sign.

```rust
//! When does each voter see the correction to Steve?

use quorumkit::raft::{Entry, Peer, StateMachine};
use std::error::Error;
use std::path::PathBuf;
use std::time::{Duration, Instant};
use std::{env, io};

struct Sign {
    name: String,
}

impl StateMachine for Sign {
    fn apply(&mut self, entry: Entry<'_>) -> io::Result<()> {
        // The driver lends us the bytes only for this call.
        self.name = String::from_utf8(entry.data.to_vec()).map_err(io::Error::other)?;
        Ok(())
    }
}

fn main() -> Result<(), Box<dyn Error>> {
    let mut args = env::args().skip(1);
    let local = args.next().ok_or("missing voter name")?;
    let directory = args.next().ok_or("missing directory")?;
    let keys = args.next().ok_or("missing TLS directory")?;
    let running = PathBuf::from(args.next().ok_or("missing run file")?);

    let voters = ["a", "b", "c"];
    let sign = Sign {
        name: String::from("Dave"),
    };

    let mut peer = Peer::create("registry", &local, directory, &voters, sign, Instant::now())?;
    peer.connect(keys, Duration::from_millis(500))?;

    let mut proposed = false;
    while peer.state()?.name == "Dave" {
        // A failed start can leave this voter waiting for a majority.
        if !running.try_exists()? {
            return Err("stopped before the rename".into());
        }

        let status = peer.status()?;
        if status.leader_ready && !proposed {
            peer.propose(Instant::now(), status.term, b"Steve")?;
            proposed = true;
        }

        peer.step(Duration::from_secs(1))?;
    }

    println!("{local}: {}", peer.state()?.name);

    // The other offices may still need this voter to learn the commit.
    while running.try_exists()? {
        peer.step(Duration::from_millis(50))?;
    }

    Ok(())
}
```

Build the example with the crate's `raft-peer` feature:

```sh
cargo build --manifest-path api/rust/Cargo.toml --target-dir build/rust \
  --features raft-peer --example peer
```

<VoterKeys />

```sh
./build/rust/debug/examples/peer a "$registry/log-a" "$registry/a" "$registry/running" & a=$!
./build/rust/debug/examples/peer b "$registry/log-b" "$registry/b" "$registry/running" & b=$!
./build/rust/debug/examples/peer c "$registry/log-c" "$registry/c" "$registry/running" & c=$!
```

```text
a: Steve
b: Steve
c: Steve
```

The leader can commit once a second voter saves the change and replies.
Each voter updates its own sign when it learns of the commit.
Dropping `peer` closes the listener and log.

<StopVoters />

## Give B a vote

Start with A as the sole voter. [Enroll both peers](./processes.md#give-b-a-vote)
before opening the TLS listeners. Use `Peer::join_as_learner` on B's
first start. Call `connect` and keep stepping B as it catches up.

1. On A, start `let read = peer.read_membership(Instant::now(), term)?`
   with the ready leader's term. Call `peer.check_membership(read)?`
   after each step. On `Some(view)`, check `view.is_stable()` and
   `view.voters`. The view owns its names. Keep it with the approval.
2. Start `let change = peer.add_voter(Instant::now(), "b", &view)?`.
   Keep stepping until `peer.check_change(change)?` gives you
   `Some(added)`. Keep driving B until `b.read_at_least(&added)?`
   returns `Some(state)`. B has now applied the new voter list.
   Both A and B have to save the next change.
3. To go back to one voter, get a new view. Call
   `peer.remove_voter(Instant::now(), "b", &view)?` and wait for
   A to confirm the removal before stopping B.

`PeerError::StaleMembership` calls for a fresh read and approval.
After `PeerError::OutcomeUnknown` or a timeout, the change can still
commit. Check membership on the current leader before continuing.

## Can we lose B too?

Give the Registry three voters. C is down, so we plan to add D and then
remove C. When can B stop for maintenance? Try [both joint changes](./changing-voters.md#can-we-afford-another-failure)
with A, B and D available.

```rust
//! C is down. When can the Registry afford to lose one more voter?

use quorumkit::raft::{Error, Voters};

fn main() -> Result<(), Error> {
    let three = ["a", "b", "c"];
    let four = ["a", "b", "c", "d"];
    let up = ["a", "b", "d"];

    let adding = Voters::joint(&three, &four)?;
    let removing = Voters::joint(&four, &up)?;

    println!("Adding D: {}", adding.can_lose(&up, 1));
    println!("Removing C: {}", removing.can_lose(&up, 1));
    println!("After removal: {}", Voters::stable(&up)?.can_lose(&up, 1));
    Ok(())
}
```

```sh
cargo run --quiet --manifest-path api/rust/Cargo.toml --example outages
```

```text
Adding D: false
Removing C: false
After removal: true
```

Both changes need three votes on the four-voter list. Wait for the
leader to confirm C's removal before stopping B. A and D can then form
a majority.

`can_lose` runs the [Lean rule][margin] in the default SDK. Pass zero
to check the names on hand. Each voter counts once per list. The check
assumes the survivors can communicate and vote. It contacts no peers.

## Start your own application

Try the first example in a separate crate:

```sh
cargo new --vcs none build/registry-rs
cargo add --manifest-path build/registry-rs/Cargo.toml --path api/rust
cp api/rust/examples/one.rs build/registry-rs/src/main.rs
cargo run --quiet --manifest-path build/registry-rs/Cargo.toml
```

To host a [live voter][driver], add `--features raft-peer` to `cargo add`.
Use `Peer::create` once per directory. Call `Peer::reopen` on restart
with fresh application state. If you save snapshots, implement `snapshot`
and `restore` on every voter. Replay can run `apply` again. Keep printing
and other I/O outside it.

For TLS, [enroll each voter](./processes.md#connect-a-voter-over-tls)
and call `connect` before the first event. `step` checks Raft's next
deadline before it waits. Use `Duration::ZERO` to poll.

For a custom transport, skip `connect` and `step`. Call `tick` by
the deadline in `status`. Send each request from
`take_requests` over an authenticated channel. Keep its ticket until
`complete`. Pass the sender from the channel to `receive` and `complete`.
On timeout, complete the call with its destination and an empty slice.
[Follow one packet](./processes.md#follow-one-packet) from A to B.

`propose` returns a log position. Match the term, index and bytes in
`apply` before replying to Alice. The command can still commit after a
timeout. [Give it a number](../java/retry.md) before retrying.

<span id="borrow-a-cashier" />
<span id="read-through-bos-receipt" />
<span id="lose-a-receipt" />

Can a voter that still lists Dave as a goose [win the next election](./index.md)?
Try a failure at the fee counter. [Restart the front desk and read through
Bob's payment](./rust-replay.md) or [lose the reply](./rust-replay.md#lose-a-receipt).
For a single value, [restart an ABD writer](../abd/rust.md).
To check on the printer, [ask a neighbor to try it](../swim/rust.md).

[margin]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Configuration.lean
[one]: https://github.com/bringhurst/quorumkit/blob/master/api/rust/examples/one.rs
[peer]: https://github.com/bringhurst/quorumkit/blob/master/api/rust/examples/peer.rs
[driver]: https://github.com/bringhurst/quorumkit/blob/master/api/rust/src/raft/peer.rs
