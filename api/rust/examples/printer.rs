//! Can B still help if A sleeps through the probe deadline?

use quorumkit::swim::{Error, Health, Report, Settings};

fn desk(subject: u64) -> Report {
    Report {
        subject,
        incarnation: 0,
        state: Health::Alive,
    }
}

fn check(woke: u64) -> Result<(), Error> {
    let shop = Settings {
        wait: 3,
        period: 10,
        grace: 20,
        copies: 3,
        room: 2,
    };

    let mut a = shop.open(1, 7, 0, &[desk(2), desk(3)])?;
    let mut b = shop.open(2, 8, 0, &[desk(1), desk(3)])?;
    let mut c = shop.open(3, 9, 0, &[desk(1), desk(2)])?;

    let lost = a.probe(0, 3, &[2])?;
    let mut step = a.timeout(woke, lost.timers[0])?;
    println!("A woke at {woke} ms. Requests: {}", step.outgoing.len());

    if let Some(ask) = step.outgoing.first() {
        let ping = b.receive(woke + 1, 1, &ask.data)?;
        let ack = c.receive(woke + 2, 2, &ping.outgoing[0].data)?;
        let reply = b.receive(woke + 3, 3, &ack.outgoing[0].data)?;

        let now = woke + 4;
        step = a.receive(now, 2, &reply.outgoing[0].data)?;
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
