---
sidebar_label: Rust
description: Run one Raft voter in a Rust simulation and three voters in separate processes with their own logs.
---

import RaftSdk from '@site/src/components/RaftSdk.mdx'
import VoterKeys from '@site/src/components/VoterKeys.mdx'
import StopVoters from '@site/src/components/StopVoters.mdx'

# Rust: Rename the Moon with Raft

Ada wants a receipt that says what the Moon was called before she
renamed it *Steve*. Can we give her the old name and keep the new one
on the sign?

## Getting started {#run-the-shop}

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

[one.rs][one] opens a shop with one voter, a log in memory and a virtual
clock. The voter owns a `String`. `mem::replace` moves the new name
onto the sign. Where does the old one go?

```rust
//! What was the Moon called before Steve?

use quorumkit::raft::{Error, Simulation};
use std::mem;

fn main() -> Result<(), Error> {
    let mut shop = Simulation::seeded(1, 42, String::from("Moon"), mem::replace)?;
    let mut leader = shop.wait_for_leader()?;

    let receipt = leader.submit("Steve")?;
    println!("Before: {}", receipt.result);
    println!("After: {}", leader.read_with_quorum()?);
    Ok(())
}
```

```sh
cargo run --quiet --manifest-path api/rust/Cargo.toml --example one
```

```text
Before: Moon
After: Steve
```

One voter can elect itself and commit the sale. `submit` waits for the
leader to apply the change. The return value of `mem::replace` goes into
`receipt.result`. The read borrows the name now on the sign.

## Three voters in separate processes

Give each cashier a sign and a private log. Just one cashier takes Ada's
order. When can the others put *Steve* on their signs?

[peer.rs][peer] runs once per cashier. `step` waits for a message or a
Raft timer. The thread that owns the voter handles
both. `apply` borrows a command for one call and copies the name onto
this cashier's sign.

```rust
//! Can all three cashiers see Steve?

use quorumkit::raft::{Entry, Peer, StateMachine};
use std::error::Error;
use std::path::PathBuf;
use std::time::{Duration, Instant};
use std::{env, io};

struct Sign {
    name: String,
}

impl StateMachine for Sign {
    fn apply(&mut self, order: Entry<'_>) -> io::Result<()> {
        self.name = String::from_utf8(order.data.to_vec()).map_err(io::Error::other)?;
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
        name: String::from("Moon"),
    };
    let mut peer = Peer::create("moon", &local, directory, &voters, sign, Instant::now())?;
    peer.connect(keys, Duration::from_millis(500))?;

    let mut proposed = false;
    while peer.state()?.name == "Moon" {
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
./build/rust/debug/examples/peer a "$shop/log-a" "$shop/a" "$shop/running" & a=$!
./build/rust/debug/examples/peer b "$shop/log-b" "$shop/b" "$shop/running" & b=$!
./build/rust/debug/examples/peer c "$shop/log-c" "$shop/c" "$shop/running" & c=$!
```

```text
a: Steve
b: Steve
c: Steve
```

The leader can commit once a second voter saves the order and replies.
Each cashier changes the sign when its own voter learns of the commit.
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
   `Some(receipt)`. Save `receipt.group` and `receipt.position`.
   Both A and B now have to save the next sale.
3. To go back to one voter, get a new view. Call
   `peer.remove_voter(Instant::now(), "b", &view)?` and wait for
   its receipt before stopping B.

`PeerError::StaleMembership` calls for a fresh read and approval.
After `PeerError::OutcomeUnknown` or a timeout, the change can still
commit. Check membership on the current leader before continuing.

## Can we lose B too?

Now the shop has three voters. C is down. We plan to add D and then
remove C. When can B stop for maintenance? Try [both joint changes](./changing-voters.md#can-we-afford-another-failure)
with A, B and D available.

```rust
//! C is down. When can the shop afford to lose one more voter?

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
removal receipt before stopping B. A and D can then form a majority.

`can_lose` runs the [Lean rule][margin] in the default SDK. Pass zero
to check the names on hand. Each voter counts once per list. The check
assumes the survivors can communicate and vote. It contacts no peers.

## Start your own application

Try the first example in a separate crate:

```sh
cargo new --vcs none build/shop-rs
cargo add --manifest-path build/shop-rs/Cargo.toml --path api/rust
cp api/rust/examples/one.rs build/shop-rs/src/main.rs
cargo run --quiet --manifest-path build/shop-rs/Cargo.toml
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
`apply` before issuing a receipt. The order can still commit after a
timeout. [Give it a number](../java/retry.md) before retrying.

<span id="borrow-a-cashier" />
<span id="read-through-bos-receipt" />
<span id="lose-a-receipt" />

What if a cashier loses power between sales? [Restart a till and replay
through Bo's receipt](./rust-replay.md) or [lose the receipt](./rust-replay.md#lose-a-receipt).
For a single value, [restart an ABD writer](../abd/rust.md).
To check on the printer, [ask a neighbor to try it](../swim/rust.md).

[margin]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Configuration.lean
[one]: https://github.com/bringhurst/quorumkit/blob/master/api/rust/examples/one.rs
[peer]: https://github.com/bringhurst/quorumkit/blob/master/api/rust/examples/peer.rs
[driver]: https://github.com/bringhurst/quorumkit/blob/master/api/rust/src/raft/peer.rs
