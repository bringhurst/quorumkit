---
sidebar_label: Rust
description: Ask B to reach the upstairs printer. Run three SWIM detectors in Rust and deliver a reply just as the probe expires.
---

# Rust: Can B beat the deadline?

The front desk A pings the upstairs printer C at 0 ms. The ping gets lost. A can
ask desk B for help after 3 ms. The trip from A to B to C and back
takes 4 ms. The probe ends at 10 ms.

What happens if A wakes at 6 ms? B can get the answer back to A at
exactly 10 ms. Try delivering the answer first.

## Run the three detectors

Follow the [Rust setup](../raft/rust.md#getting-started) for the build
tools and Rust 1.85 or newer. Enable SWIM in the SDK and the crate.
Run these commands from the repository root:

```sh
cmake -S . -B build/swim -DQUORUMKIT_BUILD_SWIM=ON
cmake --build build/swim
cmake --install build/swim --prefix "$PWD/build/swim-sdk"

export LIBRARY_PATH="$PWD/build/swim-sdk/lib"
if [[ $(uname) == Darwin ]]; then
  export DYLD_LIBRARY_PATH="$LIBRARY_PATH"
else
  export LD_LIBRARY_PATH="$LIBRARY_PATH"
fi
```

[printer.rs][example] runs all three detectors in one process. The
program moves packets by hand. Each hop takes one millisecond. If
A still has a timer after reading the reply, run it at the same time.

```rust
//! The front desk missed the printer. Can a reply at exactly 10 ms save the probe?

use quorumkit::swim::{Error, Health, Report, Settings};

fn desk(subject: u64) -> Report {
    Report {
        subject,
        incarnation: 0,
        state: Health::Alive,
    }
}

fn check(woke: u64) -> Result<(), Error> {
    let settings = Settings {
        wait: 3,
        period: 10,
        grace: 20,
        copies: 3,
        room: 2,
    };

    let mut a = settings.open(1, 7, 0, &[desk(2), desk(3)])?;
    let mut b = settings.open(2, 8, 0, &[desk(1), desk(3)])?;
    let mut c = settings.open(3, 9, 0, &[desk(1), desk(2)])?;

    // Drop the direct ping. A can still ask B if it wakes before the deadline.
    let lost = a.probe(0, 3, &[2])?;
    let mut step = a.timeout(woke, lost.timers[0])?;
    println!("A woke at {woke} ms. Requests: {}", step.outgoing.len());

    if let Some(ask) = step.outgoing.first() {
        let ping = b.receive(woke + 1, 1, &ask.data)?;
        let ack = c.receive(woke + 2, 2, &ping.outgoing[0].data)?;
        let reply = b.receive(woke + 3, 3, &ack.outgoing[0].data)?;

        let now = woke + 4;
        step = a.receive(now, 2, &reply.outgoing[0].data)?;
        // A late reply leaves the timer armed. Let it record the miss.
        if step.result.is_none() {
            step = a.timeout(now, step.timers[0])?;
        }
    }

    let result = step.result.expect("the probe finished");
    println!("{:?} at {} ms", result.outcome, result.observed_at);
    Ok(())
}

fn main() -> Result<(), Error> {
    check(3)?;
    check(6)?;
    check(12)
}
```

```sh
cargo run --quiet --manifest-path api/rust/Cargo.toml --features swim --example printer
```

```text
A woke at 3 ms. Requests: 1
Relayed(2) at 7 ms
A woke at 6 ms. Requests: 1
Missed at 10 ms
A woke at 12 ms. Requests: 0
Missed at 12 ms
```

A counts an answer that arrives [before the deadline][probe]. In the
first run `Relayed(2)` names B, the helper. In the second run the reply
arrives at the deadline. The timer finishes the probe. Try `check(5)`
to bring the same reply in at 9 ms.

In the last run A wakes 9 ms after it planned to ask B. The deadline
passed 2 ms ago. A records one miss at 12 ms and sends no requests.
Look at `result.started`, `result.deadline` and `result.observed_at`
to see how much time A lost. What happens if [several desks start to
suspect A](./delays.md)?

## Drive your own observer

Keep the [detector][binding] on the thread that opened it. Each `Step`
owns its packets, timers and observations. You can move a step to another
thread and read it after the detector drops. An invalid event returns
`Error::Invalid` and leaves `last_step()` intact. Stop on `Exhausted`
or `Unavailable`.

- Open with up to 512 distinct remote IDs from trusted discovery. Read
  `last_step()` for the starting rows and alarms. Pass trusted updates
  about those peers to `notice`.
- Use a monotone clock. Pick a live or suspected subject and up to 16
  distinct helpers once per period. Replace all timers after each step.
  Pass the whole token and the actual wake time to `timeout`.
- Send or drop each packet once. Check the route and protect the whole
  [datagram](./wire.md). Pass the authenticated sender to `receive`.
  Give probes their own queue. Limit its size and send rate. Allow up to
  1,143 bytes per packet and agree on `room` across peers.
- Apply `changes` to your local view. On orderly departure, publish
  `Health::Left` at your current incarnation through discovery and drop
  the detector. Use fresh node and boot numbers after a restart. Keep
  departed rows while old reports can arrive.

The [C API][api] calls the [Lean detector][rules]. The [proof][proof]
connects successful calls to its steps. SWIM assumes honest peers.
A missed probe gives A no authority to remove a voter.

[example]: https://github.com/bringhurst/quorumkit/blob/master/api/rust/examples/printer.rs
[binding]: https://github.com/bringhurst/quorumkit/blob/master/api/rust/src/swim/native.rs
[probe]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/Probe.lean
[api]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/swim.h
[rules]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/Detector.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History/Native.lean
