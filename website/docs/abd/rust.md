---
sidebar_label: 'Rust: Restart a writer'
description: Read an ABD register in Rust after a write times out. Recover two doors and follow the name to a third.
---

# Can a write survive a missing receipt?

Gale is due for inspection at the Registry. Alice tries to put Steve
next in line. Only the board at her door has power, and after 100
milliseconds she still has no receipt.

Pull the plug on that last door. Will Bob read *Gale* or *Steve* when
the power returns?

## Open the sign

Use `Writers::One(0)` to let Alice choose the name. Her door is number
zero. Bob and Carol read at doors one and two.

```rust
//! Alice updates one inspection board. How can Carol read Steve without it?

use quorumkit::abd::{Error, Simulation, Writers};
use std::time::Duration;

fn main() -> Result<(), Error> {
    let mut boards = Simulation::new(Writers::One(0), String::from("Gale"))?;
    boards.set_timeout(Duration::from_millis(100))?;

    // Without a second board, Alice can save Steve only on her own disk.
    boards.crash(1)?;
    boards.crash(2)?;

    match boards.write(0, "Steve") {
        Err(Error::WriteUnknown(_)) => println!("Alice got no receipt"),
        Err(error) => return Err(error),
        Ok(_) => println!("Alice got a receipt"),
    }

    // The lights go out at the front desk. Only the disk remembers Steve.
    boards.crash(0)?;
    boards.restart(0)?;
    boards.restart(1)?;
    println!("Bob: {}", boards.read(1)?);

    // The front desk closes again. Carol has to ask Bob's desk for help.
    boards.crash(0)?;
    boards.restart(2)?;
    println!("Carol: {}", boards.read(2)?);
    Ok(())
}
```

Follow the [Rust setup](../raft/rust.md#getting-started). From the checkout
root, run [doors.rs](https://github.com/bringhurst/quorumkit/blob/master/api/rust/examples/doors.rs):

```sh
cargo run --quiet --manifest-path api/rust/Cargo.toml --example doors
```

```text
Alice got no receipt
Bob: Steve
Carol: Steve
```

## What did the crash leave behind?

Alice saves Steve on her disk before sending it to the other doors.
A receipt needs a second copy. Both neighbors are offline. The timeout
leaves her write in flight. Crashing door zero loses her call.

Bob reopens two doors. His read finds Steve at Alice's door and copies
it to his own. Now Carol can find Steve through Bob. Try calling
`boards.read_with_tag(2)?` to see the counter and writer that went with
the name. The [Lean peer](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/Replica.lean)
chooses the pair and checks the replies. Follow the [proof of write-back](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Read.lean)
to see why [Bob needs both trips](./index.md#try-both-trips).

## Read B and C in Rust

Give the [reader](https://github.com/bringhurst/quorumkit/blob/master/api/rust/examples/sign.rs)
the same replies as [the C simulation](./c.md). Run `./api/rust/test.sh build/sdk/lib`
to check the packaged crate in a separate project. Look for `Bob: Steve`.
The first call to `Group::select` returns `Ok(None)`. The second names
peer 2. Try passing B's reply twice. Why does it return `Err(Error::Invalid)`?

<span id="what-if-ada-wants-her-receipt" />

## What if Alice wants her receipt?

Leave door zero online. Match `Err(Error::WriteUnknown(call))` and
restart door one. Use `call.wait(&mut boards)?` to wait for the original
receipt. A wait borrows the whole simulation because other doors can make
progress too. The returned answer belongs to you. A crash or a new call
at that door invalidates the old call number.

| Result | What can I do? |
| --- | --- |
| `Err(Error::ReadTimeout(call))` | Bring a majority online and wait on `call` again. |
| `Err(Error::WriteUnknown(call))` | Wait for the same receipt. A new write could overwrite another caller's name. |
| `Err(Error::Busy)` | The door refused the second call. Finish the first one. |
| `Err(Error::NotWriter)` | Take the write to Alice. |

<span id="what-if-bo-has-paint-too" />

## What if Bob has paint too?

Open the simulation with `Writers::All`. Start `boards.begin_write(0, "Steve")?`
and `boards.begin_write(1, "Shirley")?` before waiting on either. Call
`wait(&mut boards)?` on each write and compare the tags. With the default
seed of 42, both writers reserve counter one. Bob's writer number breaks
the tie. Carol sees *Shirley* with `boards.read_with_tag(2)?`.

Use `Simulation::seeded` to change the group size or the packet delays.
The clock counts virtual milliseconds. The default wait is ten seconds.

Keep the simulation on its opening thread. Dropping it discards its disks.
A live host must authenticate senders and keep each door's latest
[complete disk image](./c.md#can-a-one-door-register-reply-right-away).

<span id="can-bo-reopen-a-disk-that-reported-a-failed-write" />

## Can Bob reopen a disk that reported a failed write?

Try [reopen.rs](https://github.com/bringhurst/quorumkit/blob/master/api/rust/examples/reopen.rs)
with the [Rust setup](../raft/rust.md#getting-started) and
`cargo run --manifest-path api/rust/Cargo.toml --example reopen`.
This register has one door. Its disk saves Steve, then reports an error.
Does Alice get a receipt?

The [register](https://github.com/bringhurst/quorumkit/blob/master/api/rust/src/abd/register.rs)
waits for `Store::save` before releasing a step. Alice gets the disk
error. Her handle stops. Drop it to release the borrow on the disk.
Bob can now call `reopen` and read Steve. Move `self.disk.save(image)?`
after the error check. Which name survives this time?

Use `create` only for a new peer with an empty store. On restart,
use `reopen` with the same group, peer, writer policy, initial bytes
and encoding. The [recovery proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Records.lean)
assumes the host has the latest complete image. Keep the peer offline
if you lose it. `MemoryStore` loses its images at process exit.

For several doors, send each packet in `step.outgoing` to `packet.to`.
Pass the authenticated sender and `&packet.data` to `receive`. Process
the returned step the same way. Match the request in `step.completed`
to the call's `started` field. Use `retry` to resend the same request.

Run the Cargo command with `--example sign` to drive a read yourself.
Bob picks Steve, then B reports a later name. Before looking at the
output, decide whether `Group::acknowledged` can count that reply.
[Check the rule](./history.md#what-if-bob-can-write-too).
