---
sidebar_label: 'Rust: Replay two fees'
description: Restart a Raft voter in Rust and use two receipts to check how far it has replayed the fee book.
---

# Rust: Can Alice's receipt bring back the old total?

The National Goose Registry opens a new fee book. Alice pays $3 for a
certified copy of file 1042. The front desk hands her a receipt and
loses power. Bob pays $2 at the next desk for a certificate stating
that Dave is a person.

You have both receipts. When the front desk restarts, use Bob's to
wait for both payments. What do you expect to see when you hand over
Alice's older receipt?

<span id="borrow-a-cashier" />

## Borrow a voter

Give each voter a zero balance. `collect` takes a mutable reference to
one voter's total and adds a fee. The string it returns goes on the
receipt. Which of those two values will survive a call to `crash()`?

```rust
//! The front desk lost power after Alice paid $3. Will it count Bob's $2?

use quorumkit::raft::{Error, Simulation};

fn collect(total: &mut i64, fee: i64) -> String {
    // Every voter runs this rule, including on replay. Print only in the caller.
    *total += fee;
    format!("Paid ${fee}")
}

fn main() -> Result<(), Error> {
    let mut book = Simulation::new(0, collect)?;
    let mut leader = book.wait_for_leader()?;
    let alice = leader.submit(3)?;
    println!("{}", alice.result);
    println!("Total: {}", leader.read_with_quorum()?);

    let stopped = leader.crash()?;
    let mut replacement = book.wait_for_leader()?;
    println!("After the election: {}", replacement.read_with_quorum()?);

    let bob = replacement.submit(2)?;
    let mut desk = book.restart(&stopped)?;
    println!("After replay: {}", desk.read_at_least(bob.position)?);

    // Alice's position sets a minimum. It cannot rewind the fee book.
    let total = desk.read_at_least(alice.position)?;
    println!("With Alice's receipt: {total}");
    Ok(())
}
```

<span id="run-the-shop" />

## Run the example

Follow the [Rust setup](./rust.md#getting-started). From the repository root:

```sh
cargo run --quiet --manifest-path api/rust/Cargo.toml --example fees
```

```text
Paid $3
Total: 3
After the election: 3
After replay: 5
With Alice's receipt: 5
```

All three voters run in one process. Edit [fees.rs][example] and repeat
the command to start with empty disks. This book takes `i64` fees. You
can also send a `String`, a `Vec<u8>` or a command that implements
`quorumkit::Codec`.

<span id="read-through-bos-receipt" />

## Read through Bob's receipt

`wait_for_leader()` borrows the simulation because a single payment can
advance all three voters. `submit(3)` waits for the leader to apply
Alice's payment. The caller now owns `alice.result`. Try printing it
again after the crash.

Now try calling `leader.submit(2)` there. The compiler will point to
the call to `crash()` that consumed `leader`. That ends the borrow, so
the simulation can elect a replacement. Its `read_with_quorum()` checks
with a fresh majority. [Why does it count Alice's $3?](./index.md)

Take Bob's payment at the new leader. `bob.position` identifies the
entry by group, term and index. The front desk restarts on its own disk
with a balance of zero. `read_at_least(bob.position)` waits for it to
apply both payments. The desk can now answer a read through either
position without a new quorum check. Even with Alice's receipt, you get
`5`. The read includes everything the desk has applied so far.

The [scheduler][scheduler] runs the Raft drivers on a virtual clock.
The [Rust caller][caller] applies each command after the driver returns.
Keep `collect` deterministic. Printing inside that function would give
Alice another receipt every time the front desk restarted and replayed
her payment.

## Lose a receipt

Start again with three voters and the default seed of 42. Give `leader`
one virtual millisecond with `leader.set_timeout(std::time::Duration::from_millis(1))?`.
Now match on `leader.submit(3)`. Which result will you get?

| Result | What the caller knows |
| --- | --- |
| `Ok(receipt)` | The leader applied the payment. Give Alice `receipt.result`. |
| `Err(Error::NotLeader)` | This voter refused the command. Look up the leader again. |
| `Err(Error::OutcomeUnknown)` | The leader took the command. Check its outcome before charging again. |

You'll get `OutcomeUnknown`. The payment can still reach a majority.
[Run the late payment][late] to see Bob's receipt include Alice's $3.
The test puts the running total on each receipt, so Bob gets `5`.

A wait for a leader or a read can return `Error::TimedOut`. A failed
decoder or a panic during replay stops the group. Dropping the
simulation discards its in-memory disks.

To use real logs, [run a Rust process per voter](./rust.md#three-voters-in-separate-processes).
To read and write one value, [restart an ABD writer in Rust](../abd/rust.md).

[example]: https://github.com/bringhurst/quorumkit/blob/master/api/rust/examples/fees.rs
[scheduler]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/raft/simulation/schedule.cpp
[caller]: https://github.com/bringhurst/quorumkit/blob/master/api/rust/src/raft.rs
[late]: https://github.com/bringhurst/quorumkit/blob/master/api/rust/tests/raft.rs
