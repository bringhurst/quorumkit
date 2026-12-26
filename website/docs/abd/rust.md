---
sidebar_label: 'Rust: Restart a writer'
description: Read an ABD register in Rust after a write times out. Recover two doors and follow the name to a third.
---

# Can a write survive a missing receipt?

Ada writes *Steve*. Only her door has power. After 100 milliseconds
she still has no receipt. Pull the plug on that last door. Will Bo
read *Moon* or *Steve* when the power returns?

## Open the sign

Use `Writers::One(0)` to let Ada choose the name. Her door is number
zero. Bo and Charlie read at doors one and two.

```rust
//! Ada lost her receipt. Can Bo still read Steve?

use quorumkit::abd::{Error, Simulation, Writers};
use std::time::Duration;

fn main() -> Result<(), Error> {
    let mut shop = Simulation::new(Writers::One(0), String::from("Moon"))?;
    shop.set_timeout(Duration::from_millis(100))?;
    shop.crash(1)?;
    shop.crash(2)?;

    match shop.write(0, "Steve") {
        Err(Error::WriteUnknown(_)) => println!("Ada got no receipt"),
        Err(error) => return Err(error),
        Ok(_) => println!("Ada got a receipt"),
    }

    shop.crash(0)?;
    shop.restart(0)?;
    shop.restart(1)?;
    println!("Bo: {}", shop.read(1)?);

    shop.crash(0)?;
    shop.restart(2)?;
    println!("Charlie: {}", shop.read(2)?);
    Ok(())
}
```

Follow the [Rust setup](../raft/rust.md#run-the-shop). From the checkout
root, run [doors.rs](https://github.com/bringhurst/quorumkit/blob/master/api/rust/examples/doors.rs):

```sh
cargo run --quiet --manifest-path api/rust/Cargo.toml --example doors
```

```text
Ada got no receipt
Bo: Steve
Charlie: Steve
```

## What did the crash leave behind?

Ada saves Steve on her disk before sending it to the other doors.
A receipt needs a second copy. Both neighbors are offline. The timeout
leaves her write in flight. Crashing door zero loses her call.

Bo reopens two doors. His read finds Steve at Ada's door and copies
it to his own. Now Charlie can find Steve through Bo. Try calling
`shop.read_with_tag(2)?` to see the counter and writer that went with
the name. The [Lean peer](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/Replica.lean)
chooses the pair and checks the replies. Follow the [proof of write-back](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Read.lean)
to see why [Bo needs both trips](./index.md#try-both-trips).

## Read B and C in Rust

Give the [reader](https://github.com/bringhurst/quorumkit/blob/master/api/rust/examples/sign.rs)
the same replies as [the C shop](./c.md). Run `./api/rust/test.sh build/sdk/lib`
to check the packaged crate in a separate project. Look for `Bo: Steve`.
The first call to `Group::select` returns `Ok(None)`. The second names
peer 2. Try passing B's reply twice. Why does it return `Err(Error::Invalid)`?

## What if Ada wants her receipt?

Leave door zero online. Match `Err(Error::WriteUnknown(call))` and
restart door one. Use `call.wait(&mut shop)?` to wait for the original
receipt. A wait borrows the whole shop because other doors can make
progress too. The returned answer belongs to you. A crash or a new call
at that door invalidates the old call number.

| Result | What can I do? |
| --- | --- |
| `Err(Error::ReadTimeout(call))` | Bring a majority online and wait on `call` again. |
| `Err(Error::WriteUnknown(call))` | Wait for the same receipt. A new write could overwrite another customer's name. |
| `Err(Error::Busy)` | The door refused the second call. Finish the first one. |
| `Err(Error::NotWriter)` | Take the write to Ada. |

## What if Bo has paint too?

Open the shop with `Writers::All`. Start `shop.begin_write(0, "Steve")?`
and `shop.begin_write(1, "Shirley")?` before waiting on either. Call
`wait(&mut shop)?` on each write and compare the tags. With the default
seed of 42, both writers reserve counter one. Bo's writer number breaks
the tie. Charlie sees *Shirley* with `shop.read_with_tag(2)?`.

Use `Simulation::seeded` to change the group size or the packet delays.
The clock counts virtual milliseconds. The default wait is ten seconds.

Keep the shop on its opening thread. Dropping it discards its disks.
A live host must authenticate senders and keep each door's latest
[complete disk image](./c.md#can-a-one-door-shop-reply-right-away).

## Can Bo reopen a disk that reported a failed write?

Try [reopen.rs](https://github.com/bringhurst/quorumkit/blob/master/api/rust/examples/reopen.rs)
with the [Rust setup](../raft/rust.md#run-the-shop) and
`cargo run --manifest-path api/rust/Cargo.toml --example reopen`.
This shop has one door. Its disk saves Steve, then reports an error.
Does Ada get a receipt?

The [register](https://github.com/bringhurst/quorumkit/blob/master/api/rust/src/abd/register.rs)
waits for `Store::save` before releasing a step. Ada gets the disk
error. Her handle stops. Drop it to release the borrow on the disk.
Bo can now call `reopen` and read Steve. Move `self.disk.save(image)?`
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
In [sign.rs](https://github.com/bringhurst/quorumkit/blob/master/api/rust/examples/sign.rs),
`Group::select` returns `Ok(None)` until a majority answers. Keep the
selected peer's tag and bytes together. `Group::acknowledged` checks
the replies to that copy. What if B already saved a later name?
