---
sidebar_label: Rust
description: Take an order in Rust, crash the leader and use a receipt to wait for replay in a Raft simulation.
---

# Rust: How far should a restarted till replay?

Ada pays $3. The cashier hands her a receipt and loses power. Bo pays
$2 at the next till. When we plug the first till back in, how can we
ask it to show a balance that includes Bo's order?

## Borrow a cashier

Open the shop with a zero balance and a rule for each sale. The rule
gets a mutable reference to one voter's total and the price on the
order. Its return value goes on the receipt.

```rust
//! Ada pays $3. Will the next leader remember the sale?

use quorumkit::raft::{Error, Simulation};

fn sell(total: &mut i64, price: i64) -> String {
    *total += price;
    format!("Paid ${price}")
}

fn main() -> Result<(), Error> {
    let mut shop = Simulation::new(0, sell)?;
    let mut leader = shop.wait_for_leader()?;
    let ada = leader.submit(3)?;
    println!("{}", ada.result);
    println!("Total: {}", leader.read_with_quorum()?);

    let stopped = leader.crash()?;
    let mut replacement = shop.wait_for_leader()?;
    println!("After the election: {}", replacement.read_with_quorum()?);

    let bo = replacement.submit(2)?;
    let mut cashier = shop.restart(&stopped)?;
    println!("After replay: {}", cashier.read_at_least(bo.position)?);
    Ok(())
}
```

## Run the shop

Use Rust 1.85 or later with the [native build tools](../how-to/build-and-test.md).
Build the SDK and the crate from the same checkout. From the repository
root on Linux or macOS:

```sh
cmake -S . -B build -DBUILD_TESTING=OFF -DCMAKE_INSTALL_LIBDIR=lib
cmake --build build --parallel 4
cmake --install build --prefix "$PWD/build/sdk"

export LIBRARY_PATH="$PWD/build/sdk/lib"
if [[ $(uname) == Darwin ]]; then
  export DYLD_LIBRARY_PATH="$LIBRARY_PATH"
else
  export LD_LIBRARY_PATH="$LIBRARY_PATH"
fi

cargo run --quiet --manifest-path api/rust/Cargo.toml --example till
```

```text
Paid $3
Total: 3
After the election: 3
After replay: 5
```

Edit [till.rs](https://github.com/bringhurst/quorumkit/blob/master/api/rust/examples/till.rs)
and repeat the last command. To start a separate application, keep the
same shell open and run:

```sh
cargo new --vcs none build/shop-rs
cargo add --manifest-path build/shop-rs/Cargo.toml --path api/rust
cp api/rust/examples/till.rs build/shop-rs/src/main.rs
cargo run --quiet --manifest-path build/shop-rs/Cargo.toml
```

The linker and loader need the SDK libraries together. Keep the Lean
runtime and both simulation libraries beside `libquorumkit_native`.
The example uses `i64` prices. You can also send a `String`, a `Vec<u8>`
or a command that implements `quorumkit::Codec`.

## Read through Bo's receipt

`wait_for_leader()` borrows the shop because one sale can advance all
three voters. `submit(3)` waits for the leader to apply Ada's order.
`ada.result` belongs to the caller. Try printing it again after the
crash. Now try calling `leader.submit(2)` there. The compiler will
point to the call to `crash()` that consumed `leader`.

That leaves the shop free to elect a replacement. Its `read_with_quorum()`
checks with a fresh majority. [Why does it count Ada's $3?](./index.md)

Take Bo's order at the new till. His receipt gives us `bo.position`,
the term and index of his sale in this shop. The first till restarts
on its own disk with an empty balance. `read_at_least(bo.position)`
waits for it to replay both sales. A later order can show up too.
This read needs no new quorum check.

Each voter runs `sell` on its own state. The [native scheduler](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/raft/simulation/schedule.cpp)
runs the Raft drivers on a virtual clock. The [Rust caller](https://github.com/bringhurst/quorumkit/blob/master/api/rust/src/raft.rs)
applies each command after the driver returns. Keep the rule deterministic
and print the receipt in the caller. Replay runs the rule again.

## Lose a receipt

The default shop has three voters and seed 42. Give `leader` one virtual
millisecond with `leader.set_timeout(std::time::Duration::from_millis(1))?`.
Now match on `leader.submit(3)`. Which error will you get?

| Result | What the shop knows |
| --- | --- |
| `Ok(receipt)` | The leader applied the order. Take `receipt.result` to the customer. |
| `Err(Error::NotLeader)` | This voter refused the order. Look up the leader again. |
| `Err(Error::OutcomeUnknown)` | The leader took the order. Check its outcome before charging again. |

You'll get `OutcomeUnknown`. The sale can still reach a majority.
[Run the late sale](https://github.com/bringhurst/quorumkit/blob/master/api/rust/tests/raft.rs)
to see Bo's receipt include Ada's $3. A wait for a leader or a read
can return `Error::TimedOut`. A failed decoder or a panic during replay
stops the group. Dropping the shop discards its in-memory disks.

For a live service, follow the [driver through a disk write](./architecture-overview.md).
To read and write one value, [restart an ABD writer in Rust](../abd/rust.md).
