# Does the next leader remember Ada's order?

Ada pays $3 and takes her receipt. Cut the power at her till. Ask the
new leader for the balance.

```rust
use quorumkit::raft::{Error, Simulation};

fn main() -> Result<(), Error> {
    let mut shop = Simulation::new(0, |total: &mut i64, price: i64| *total += price)?;
    let mut leader = shop.wait_for_leader()?;
    let ada = leader.submit(3)?;

    let stopped = leader.crash()?;
    assert_eq!(*shop.wait_for_leader()?.read_with_quorum()?, 3);
    assert_eq!(*shop.restart(&stopped)?.read_at_least(ada.position)?, 3);
    Ok(())
}
```

The sale survives. Now [take a second order](examples/till.rs) at the
new till. Pass its position to the first voter when it comes back. How
far will it replay? Follow the [Rust walkthrough](https://quorumkit.org/docs/raft/rust).

## Run the shop

Use Rust 1.85 or later and the native SDK from this checkout. From the repository
root on Linux or macOS:

```sh
cmake -S . -B build -DBUILD_TESTING=OFF -DCMAKE_INSTALL_LIBDIR=lib
cmake --build build --parallel 4
cmake --install build --prefix "$PWD/build/sdk"
./api/rust/test.sh build/sdk/lib
```

The script builds a separate shop from the packaged crate. Keep
`libquorumkit_native`, `libquorumkit_raft_simulation`,
`libquorumkit_abd_simulation` and the Lean runtime together. To run
the example directly, point the linker and loader at the SDK:

```sh
export LIBRARY_PATH="$PWD/build/sdk/lib"
export LD_LIBRARY_PATH="$LIBRARY_PATH"       # Linux
export DYLD_LIBRARY_PATH="$LIBRARY_PATH"  # macOS
cargo run --manifest-path api/rust/Cargo.toml --example till
```

`Simulation::new` starts three voters with seed 42. Each voter gets a
clone of the initial state. Use `i64`, `String` or `Vec<u8>` for orders,
or implement `quorumkit::Codec`. Give the same command the same meaning on
replay. The group stops if the rule panics or a voter fails to decode a
committed order. Dropping the group discards its in-memory disks.

## Did Ada's write take effect?

Run `cargo run --manifest-path api/rust/Cargo.toml --example doors`.
[Cut the power](examples/doors.rs) after a write times out. Only one
disk has Steve. Bring two doors back online. Which name will Bo read?
Follow the [ABD walkthrough](https://quorumkit.org/docs/abd/rust).

Now give Bo a paintbrush too:

```rust
use quorumkit::abd::{Error, Simulation, Writers};

fn main() -> Result<(), Error> {
    let mut shop = Simulation::new(Writers::All, String::from("Moon"))?;
    let ada = shop.begin_write(0, "Steve")?;
    let bo = shop.begin_write(1, "Shirley")?;

    println!("Ada: {:?}", ada.wait(&mut shop)?.tag);
    println!("Bo: {:?}", bo.wait(&mut shop)?.tag);
    println!("Charlie: {}", shop.read(2)?);
    Ok(())
}
```

Both writers reserve counter one. Bo's writer number breaks the tie.
Charlie reads Shirley. Use `read_with_tag(2)` to get the winning tag too.

## Did the disk save Steve?

Use `abd::Options` to run one peer with your own storage and network.
Start with one door. Can Ada get her receipt in the first step?

```rust
use quorumkit::abd::{Completion, MemoryStore, Options, RegisterError, Writers};

fn main() -> Result<(), RegisterError> {
    let sign = Options {
        name: b"sign",
        peers: 1,
        writers: Writers::One(0),
        initial: b"Moon",
        encoding: b"bytes",
    };
    let mut disk = MemoryStore::default();

    let mut ada = sign.create(0, &mut disk)?;
    let sale = ada.begin_write(b"Steve")?;
    assert!(matches!(sale.completed, Some(Completion::Written(_))));
    drop(ada);

    let mut bo = sign.reopen(0, &mut disk)?;
    let Some(Completion::Read(answer)) = bo.begin_read()?.completed else {
        panic!("one door has all the replies");
    };
    assert_eq!(answer.value, b"Steve");
    Ok(())
}
```

A single door has a majority. Now run `--example reopen` to
[lose contact with the disk](examples/reopen.rs) after saving Steve.
Ada gets `RegisterError::Store`. Bo can read Steve after a restart.

For a larger group send each `step.outgoing` packet to `packet.to`.
Call `receive` with the authenticated sender number and `&packet.data`.
Process the step it returns the same way. Match the request in each
completion to the call's `started` field. Use `retry` to resend the
same request and `status` to check which call is pending.

Each peer borrows one `Store` until you drop the peer. Publish the
`Image` and its generation together on stable storage before returning
from `save`. Protect against rollback. `MemoryStore` lasts only for this
process.

## Which name can Bo take home?

Run the command above with `--example sign` to try an ABD read. Ada
gets *Steve* to door C before the power fails. Bo reads B and C.
B still says *Moon*. Ask the [Rust sign](examples/sign.rs) which name
to copy. Now let B move on to *Shirley* before it answers the copy.
What will Bo print?

`quorumkit::abd` exposes the [register rules](https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/abd.h).
`Group::select` returns a peer number. Keep the corresponding tag and bytes
for the whole write-back. `Ok(None)` means wait for more reports.
`Group::acknowledged` returns `Ok(false)` until enough servers answer.
Try giving it C's answer twice. The result is `Err(Error::Invalid)`.

The example keeps its values in memory. A host must authenticate senders,
authorize writers and save request numbers, reservations and changes to
stable storage before sending. Follow the [Lean proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Native.lean)
from the selected peer to the bytes Bo can copy. See the [ABD guide](https://quorumkit.org/docs/abd)
for the rest of the read.
