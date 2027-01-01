//! Can a delayed reply finish the next probe? The new probe has its own
//! sequence number. A report on the delayed packet can still reach A.

#![cfg(feature = "swim")]

use quorumkit::swim::{
    Error, Health, Observation, Outcome, Report, Settings, Step, Timer, TimerKind, View,
};

const SETTINGS: Settings = Settings {
    wait: 3,
    period: 10,
    grace: 20,
    copies: 3,
    room: 2,
};

fn alive(subject: u64) -> Report {
    Report {
        subject,
        incarnation: 0,
        state: Health::Alive,
    }
}

fn packet(step: &Step, to: u64) -> &[u8] {
    assert_eq!(step.outgoing.len(), 1);
    assert_eq!(step.outgoing[0].to, to);
    &step.outgoing[0].data
}

#[test]
fn helper_zero_closes_before_a_reads_the_reply() -> Result<(), Error> {
    let mut a = SETTINGS.open(1, 7, 0, &[alive(0), alive(3)])?;
    let mut c = SETTINGS.open(3, 8, 0, &[alive(1), alive(0)])?;
    let mut helpers = vec![0];
    let ping = a.probe(10, 3, &helpers)?;
    helpers.clear();

    let ask = Timer {
        kind: TimerKind::Ask,
        observer: 1,
        subject: 3,
        boot: 7,
        sequence: 1,
        incarnation: 0,
        due: 13,
    };
    assert_eq!(ping.timers, [ask]);

    let held = c.receive(11, 1, packet(&ping, 3))?;
    let request = a.timeout(13, ask)?;
    let deadline = Timer {
        kind: TimerKind::Deadline,
        due: 20,
        ..ask
    };
    assert_eq!(request.timers, [deadline]);

    let relay = {
        let mut b = SETTINGS.open(0, 9, 0, &[alive(1), alive(3)])?;
        let retry = b.receive(14, 1, packet(&request, 0))?;
        let ack = c.receive(15, 0, packet(&retry, 3))?;

        b.receive(16, 3, packet(&ack, 0))?
    };
    drop(c);

    let end = a.receive(17, 0, packet(&relay, 1))?;
    let first = Observation {
        outcome: Outcome::Relayed(0),
        observer: 1,
        subject: 3,
        boot: 7,
        sequence: 1,
        incarnation: 0,
        started: 10,
        deadline: 20,
        observed_at: 17,
    };
    assert_eq!(end.result, Some(first));
    assert!(end.timers.is_empty());

    let next = a.probe(20, 3, &[])?;
    let late = a.receive(21, 3, packet(&held, 1))?;
    assert!(late.result.is_none());
    assert_eq!(late.timers, next.timers);
    assert!(a.timeout(31, deadline)?.result.is_none());

    let miss = a.timeout(36, next.timers[0])?;
    drop(a);

    assert!(miss.outgoing.is_empty());
    assert_eq!(
        miss.result,
        Some(Observation {
            outcome: Outcome::Missed,
            sequence: 2,
            started: 20,
            deadline: 30,
            observed_at: 36,
            ..first
        })
    );
    assert_eq!(
        miss.timers,
        [Timer {
            kind: TimerKind::Expire,
            boot: 0,
            sequence: 0,
            due: 56,
            ..ask
        }]
    );
    assert_eq!(miss.changes[0].report.state, Health::Suspect);
    assert_eq!(miss.changes[0].observed_at, 36);
    assert_eq!(&packet(&ping, 3)[..5], b"SWIM1");
    Ok(())
}

#[test]
fn restart_with_the_same_deadline() -> Result<(), Error> {
    let suspect = Report {
        state: Health::Suspect,
        ..alive(3)
    };
    let (alarm, direct, relay, first, last) = {
        let mut a = SETTINGS.open(1, 7, 0, &[alive(0), alive(3)])?;
        let mut b = SETTINGS.open(0, 9, 0, &[alive(1), alive(3)])?;
        let mut c = SETTINGS.open(3, 8, 0, &[alive(1), alive(0)])?;
        let alarm = a.notice(0, suspect)?.timers[0];
        let ping = a.probe(10, 3, &[0])?;
        let direct = c.receive(11, 1, packet(&ping, 3))?;
        let ask = a.timeout(13, ping.timers[0])?;
        let retry = b.receive(14, 1, packet(&ask, 0))?;
        let ack = c.receive(15, 0, packet(&retry, 3))?;
        let relay = b.receive(16, 3, packet(&ack, 0))?;
        (alarm, direct, relay, ping.timers[0], ask.timers[0])
    };

    // Start from discovery. The sequence and all three due times match
    // those of the old observer. Its destination and boot have changed.
    let mut back = SETTINGS.open(6, 17, 0, &[alive(0), suspect])?;
    let ping = back.probe(10, 3, &[0])?;
    let stale = back.timeout(13, first)?;
    assert!(stale.outgoing.is_empty());
    assert_eq!(stale.timers, ping.timers);
    let waiting = back.timeout(13, ping.timers[0])?;
    for (sender, answer) in [(3, &direct), (0, &relay)] {
        assert_eq!(
            back.receive(17, sender, packet(answer, 1)),
            Err(Error::Invalid)
        );
    }
    for timer in [last, alarm] {
        assert_eq!(timer.due, 20);
        let late = back.timeout(20, timer)?;
        assert!(late.changes.is_empty() && late.result.is_none());
        assert_eq!(late.timers, waiting.timers);
    }

    let current = Report {
        incarnation: direct.incarnation,
        ..alive(3)
    };
    assert_eq!(current.incarnation, 1);
    assert_eq!(back.notice(20, current)?.changes[0].report, current);
    let miss = back.timeout(20, waiting.timers[0])?;
    assert_eq!(
        miss.result,
        Some(Observation {
            outcome: Outcome::Missed,
            observer: 6,
            subject: 3,
            boot: 17,
            sequence: 1,
            incarnation: 0,
            started: 10,
            deadline: 20,
            observed_at: 20
        })
    );
    assert!(miss.timers.is_empty() && miss.changes.is_empty());
    Ok(())
}

#[test]
fn a_worker_can_deliver_a_packet_after_the_sender_drops() -> Result<(), Error> {
    let ping = {
        let mut a = SETTINGS.open(1, 7, 0, &[alive(3)])?;
        a.probe(0, 3, &[])?
    };

    let ack = std::thread::spawn(move || {
        let mut c = SETTINGS.open(3, 8, 0, &[alive(1)])?;
        c.receive(1, 1, packet(&ping, 3))
    })
    .join()
    .unwrap()?;

    assert_eq!(&packet(&ack, 1)[..5], b"SWIM1");
    Ok(())
}

#[test]
fn old_ack_brings_a_new_incarnation() -> Result<(), Error> {
    let mut a = SETTINGS.open(1, 7, 0, &[alive(3)])?;
    let mut c = SETTINGS.open(3, 8, 0, &[alive(1)])?;
    let suspect = Report {
        state: Health::Suspect,
        ..alive(3)
    };
    let alarm = a.notice(0, suspect)?.timers[0];
    let ping = a.probe(0, 3, &[])?;
    let held = c.receive(1, 1, packet(&ping, 3))?;
    assert_eq!(held.incarnation, 1);
    assert_eq!(a.timeout(10, ping.timers[0])?.timers, [alarm]);

    let second = a.probe(10, 3, &[])?;
    let late = a.receive(11, 3, packet(&held, 1))?;
    let current = Report {
        incarnation: 1,
        ..alive(3)
    };
    assert_eq!(
        late.changes,
        [View {
            observer: 1,
            report: current,
            observed_at: 11
        }]
    );
    assert_eq!(late.timers, [second.timers[0]]);
    assert!(late.result.is_none());

    let end = a.timeout(20, late.timers[0])?;
    let miss = end.result.unwrap();
    assert_eq!(miss.outcome, Outcome::Missed);
    assert_eq!(miss.incarnation, 0);
    assert!(end.changes.is_empty());
    assert!(end.timers.is_empty());
    assert!(a.timeout(20, alarm)?.changes.is_empty());
    assert!(a.notice(21, suspect)?.changes.is_empty());

    let left = Report {
        state: Health::Left,
        ..current
    };
    assert_eq!(a.notice(22, left)?.changes[0].report, left);
    assert!(a.notice(23, current)?.changes.is_empty());
    assert_eq!(a.probe(24, 3, &[]), Err(Error::Invalid));
    Ok(())
}

#[test]
fn only_a_complete_ack_from_c_finishes_the_probe() -> Result<(), Error> {
    let settings = Settings {
        room: 0,
        ..SETTINGS
    };
    let mut a = settings.open(1, u64::MAX, 0, &[alive(3), alive(0)])?;
    let suspect = Report {
        state: Health::Suspect,
        ..alive(3)
    };
    let alarm = a.notice(9, suspect)?.timers[0];
    let mut ping = a.probe(10, 3, &[])?;
    let original = ping.clone();
    ping.outgoing[0].data.fill(0);
    ping.timers.clear();
    assert_eq!(a.last_step()?, original);

    // SWIM1, sender C, ACK, no gossip, destination A and the probe ID.
    let mut ack = b"SWIM1".to_vec();
    ack.extend(3u64.to_be_bytes());
    ack.extend([2, 0]);
    for word in [1, 1, u64::MAX, 1, 3] {
        ack.extend(word.to_be_bytes());
    }

    for len in 0..ack.len() {
        assert_eq!(a.receive(99, 3, &ack[..len]), Err(Error::Invalid));
        assert_eq!(a.last_step()?, original);
    }

    ack.push(0);
    assert_eq!(a.receive(99, 3, &ack), Err(Error::Invalid));
    ack.pop();

    assert_eq!(a.receive(99, 0, &ack), Err(Error::Invalid));
    assert_eq!(a.receive(99, 3, &[0; 1144]), Err(Error::Invalid));
    assert_eq!(a.probe(99, 0, &[]), Err(Error::Invalid));
    assert_eq!(a.last_step()?, original);

    let answer = a.receive(12, 3, &ack)?;
    assert_eq!(answer.result.unwrap().outcome, Outcome::Direct);
    assert_eq!(answer.timers, [alarm]);
    assert_eq!(a.timeout(29, alarm)?.changes[0].report.state, Health::Dead);
    Ok(())
}

#[test]
fn full_inventory_and_packet() -> Result<(), Error> {
    let settings = Settings {
        room: 64,
        ..SETTINGS
    };
    let mut rows: Vec<_> = (0..513)
        .map(|subject| Report {
            subject,
            incarnation: u64::MAX - subject,
            state: Health::Suspect,
        })
        .collect();
    assert!(matches!(
        settings.open(u64::MAX, 5, 0, &rows),
        Err(Error::Invalid)
    ));

    rows.pop();
    let mut a = settings.open(u64::MAX, 5, 5, &rows)?;
    let initial = a.last_step()?;
    assert_eq!(initial.changes.len(), 512);
    assert_eq!(initial.changes[511].report, rows[511]);
    assert_eq!(initial.timers.len(), 512);
    assert_eq!(initial.timers[0].incarnation, u64::MAX);
    rows.clear();

    let helpers: Vec<_> = (1..=17).collect();
    assert_eq!(a.probe(5, 0, &helpers), Err(Error::Invalid));
    assert_eq!(a.probe(u64::MAX - 9, 0, &[]), Err(Error::Exhausted));
    assert_eq!(a.last_step()?, initial);

    let ping = a.probe(6, 0, &helpers[..16])?;
    assert_eq!(ping.timers.len(), 513);
    let ask = a.timeout(9, ping.timers[0])?;
    assert_eq!(ask.outgoing.len(), 16);
    for (index, request) in ask.outgoing.iter().enumerate() {
        assert_eq!(request.to, helpers[index]);
        assert_eq!(request.data.len(), if index < 2 { 72 } else { 55 });
    }

    let missed = a.timeout(16, ask.timers[0])?;
    assert_eq!(missed.result.unwrap().incarnation, u64::MAX);
    assert_eq!(missed.timers, initial.timers);

    for &alarm in &missed.timers[..64] {
        a.timeout(25, alarm)?;
    }

    let full = a.probe(26, 64, &[])?;
    let data = packet(&full, 64);
    assert_eq!(data.len(), 1143);
    let peers: Vec<_> = (0..64).chain([u64::MAX]).map(alive).collect();

    let mut b = settings.open(64, 6, 0, &peers)?;
    let seen = b.receive(27, u64::MAX, data)?;
    assert_eq!(seen.changes.len(), 64);
    let last = Report {
        subject: 63,
        incarnation: u64::MAX - 63,
        state: Health::Dead,
    };
    assert_eq!(
        seen.changes[63],
        View {
            observer: 64,
            report: last,
            observed_at: 27
        }
    );
    Ok(())
}

#[test]
fn opening_errors_and_the_last_tick() -> Result<(), Error> {
    let mut alone = SETTINGS.open(1, 7, 0, &[])?;
    assert!(alone.last_step()?.changes.is_empty());
    assert_eq!(alone.probe(0, 3, &[]), Err(Error::Invalid));

    for settings in [
        Settings {
            wait: 0,
            ..SETTINGS
        },
        Settings {
            period: 8,
            ..SETTINGS
        },
        Settings {
            grace: 0,
            ..SETTINGS
        },
        Settings {
            room: 65,
            ..SETTINGS
        },
    ] {
        assert!(matches!(settings.open(1, 7, 0, &[]), Err(Error::Invalid)));
    }

    assert!(matches!(
        SETTINGS.open(1, 7, 0, &[alive(1)]),
        Err(Error::Invalid)
    ));
    assert!(matches!(
        SETTINGS.open(1, 7, 0, &[alive(3); 2]),
        Err(Error::Invalid)
    ));

    let rows = [Report {
        state: Health::Suspect,
        ..alive(3)
    }];
    assert!(matches!(
        SETTINGS.open(1, 7, u64::MAX - 19, &rows),
        Err(Error::Exhausted)
    ));

    let mut a = SETTINGS.open(1, 7, u64::MAX - 20, &rows)?;
    let alarm = a.last_step()?.timers[0];
    assert_eq!(alarm.due, u64::MAX);
    assert_eq!(
        a.timeout(u64::MAX, Timer { boot: 7, ..alarm }),
        Err(Error::Invalid)
    );

    let end = a.timeout(u64::MAX, alarm)?;
    assert_eq!(end.changes[0].report.state, Health::Dead);
    assert_eq!(end.changes[0].observed_at, u64::MAX);
    Ok(())
}
