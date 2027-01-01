//! Which sign reaches disk if an encoder misses the next correction?

use super::{Registry, Sign};
use quorumkit::raft::{
    Peer, PeerError, SaveResult, SnapshotAction, SnapshotAdmission, SnapshotCheck, SnapshotGrace,
    SnapshotLimits, SnapshotPlace, SnapshotPolicy, SnapshotPool, SnapshotRate, SnapshotRequest,
    SnapshotSkip, SnapshotTicket, StateMachine, TransferLimits, TransferPool,
};
use std::sync::mpsc;
use std::thread;
use std::time::{Duration, Instant};

fn limits() -> SnapshotLimits {
    SnapshotLimits {
        jobs: 1,
        memory_bytes: 1 << 20,
        staging_bytes: 1 << 20,
        reserve_bytes: 4096,
        pace: None,
    }
}

fn request(now: Instant) -> SnapshotRequest {
    SnapshotRequest {
        policy: SnapshotPolicy {
            max_log_entries: Some(2),
            ..SnapshotPolicy::default()
        },
        check: SnapshotCheck::Routine,
        max_state_bytes: 8,
        host_bytes: 256,
        growth_bytes: 4096,
        block_bytes: 4096,
        minimum: 0,
        deadline: now + Duration::from_secs(2),
        free_bytes: Some(1 << 20),
        grace: None,
    }
}

fn reserved(answer: SnapshotAdmission) -> SnapshotTicket {
    match answer {
        SnapshotAdmission::Reserved(job) => job,
        SnapshotAdmission::Skipped(reason) => panic!("unexpected refusal: {reason:?}"),
    }
}

fn skipped(answer: SnapshotAdmission) -> SnapshotSkip {
    match answer {
        SnapshotAdmission::Skipped(reason) => reason,
        SnapshotAdmission::Reserved(job) => panic!("unexpected job through {}", job.index()),
    }
}

#[test]
fn correction_during_encoding() -> Result<(), PeerError> {
    let start = Instant::now();
    let pool = SnapshotPool::new(start, limits())?;
    let registry = Registry::new();
    let mut a = registry.create("a", &["a"], start)?;
    let now = a.status()?.deadline;
    a.tick(now)?;
    let term = a.status()?.term;
    let first = a.propose(now, term, b"Dave")?;
    let request = request(now);
    let job = reserved(pool.reserve(&mut a, now, request)?);
    assert_eq!(job.trigger(), SnapshotAction::Entries);
    assert_eq!(job.index(), first.index);

    // The worker can borrow neither the voter nor the live application.
    let frozen = a.state()?.name.clone();
    let (resume, go) = mpsc::channel();
    let worker = thread::spawn(move || {
        go.recv().unwrap();
        (job, frozen)
    });
    let SnapshotPlace::Join(bob) = SnapshotPool::ask(&mut a, now, 0)?.place else {
        panic!("expected the current job");
    };
    assert_eq!(bob.target(), first.index);
    let edit = a.propose(now, term, b"Steve")?;
    let SnapshotPlace::Defer(carol) = SnapshotPool::ask(&mut a, now, 0)?.place else {
        panic!("expected a later job");
    };
    assert_eq!(carol.target(), edit.index);
    assert!(matches!(a.snapshot(now), Err(PeerError::Busy)));
    resume.send(()).unwrap();
    let (mut stale, state) = worker.join().unwrap();
    assert_eq!(state, b"Dave");
    assert_eq!(stale.publish(&mut a, now, &state)?, None);
    assert!(matches!(
        stale.publish(&mut a, now, &state),
        Err(PeerError::Invalid)
    ));
    assert_eq!(
        skipped(pool.reserve(&mut a, now, request)?),
        SnapshotSkip::Running
    );
    drop(state);
    drop(stale);
    assert!(a.latest_snapshot_save()?.is_none());

    let pending = bob.check(&mut a, now)?;
    assert_eq!(pending.place, SnapshotPlace::Ready(bob));
    assert_eq!(pending.wanted, Some(edit.index));
    let request = SnapshotRequest {
        minimum: pending.wanted.unwrap(),
        ..request
    };
    let mut current = reserved(pool.reserve(&mut a, now, request)?);
    let bytes = a.state()?.snapshot().unwrap();
    assert_eq!(current.publish(&mut a, now, &bytes)?, Some(edit));
    drop(bytes);
    drop(current);
    assert_eq!(
        skipped(pool.reserve(&mut a, now, request)?),
        SnapshotSkip::Unchanged(Some(edit.index))
    );
    for wait in [bob, carol] {
        let result = wait.check(&mut a, now)?;
        assert_eq!(result.place, SnapshotPlace::Covered);
        assert_eq!(result.base, Some(edit));
        assert_eq!(result.wanted, None);
    }
    assert_eq!(a.take_snapshot_saves()?.records.len(), 1);
    drop(a);

    let mut back = registry.reopen("a", now)?;
    assert!(matches!(bob.check(&mut back, now), Err(PeerError::Invalid)));
    assert_eq!(
        SnapshotPool::ask(&mut back, now, first.index)?.base,
        Some(edit)
    );
    assert_eq!(back.state()?.name, b"Steve");
    assert_eq!(back.diagnostics()?.last_restore, Some(edit));
    Ok(())
}

fn open(registry: &Registry, start: Instant, now: Instant) -> Result<Peer<Sign>, PeerError> {
    let mut a = registry.create("a", &["a"], start)?;
    a.tick(now)?;
    a.propose(now, a.status()?.term, b"Steve")?;
    Ok(a)
}

#[test]
fn separate_clock_origins() -> Result<(), PeerError> {
    let start = Instant::now();
    let now = start + Duration::from_secs(5);
    let stage = 66 * 4096;
    let pool = SnapshotPool::new(
        start,
        SnapshotLimits {
            pace: Some(SnapshotRate {
                bytes_per_second: stage,
                burst_bytes: stage,
            }),
            ..limits()
        },
    )?;
    let first = Registry::new();
    let mut a = open(&first, start, now)?;
    let request = request(now);
    let job = reserved(pool.reserve(&mut a, now, request)?);

    // Drop the canceled ticket on the second thread. The second voter
    // opened two seconds later. Both share one rate bucket.
    thread::scope(|scope| {
        scope
            .spawn(|| -> Result<(), PeerError> {
                let second = Registry::new();
                let mut b = open(&second, start + Duration::from_secs(2), now)?;
                assert_eq!(
                    skipped(pool.reserve(&mut b, now, request)?),
                    SnapshotSkip::Full
                );
                drop(job);
                let retry = now + Duration::from_secs(1);
                assert_eq!(
                    skipped(pool.reserve(&mut b, now, request)?),
                    SnapshotSkip::Paced(retry)
                );
                let mut due = reserved(pool.reserve(&mut b, retry, request)?);
                assert_eq!(due.publish(&mut b, retry, b"Steve")?.unwrap().index, 2);
                Ok(())
            })
            .join()
            .unwrap()
    })?;
    Ok(())
}

// Both groups have an A and a B. Each B needs its own image before
// the leader can send the next entry.
fn prepare_offer(
    registry: &Registry,
    group: &str,
    start: Instant,
    pool: &TransferPool,
) -> Result<Peer<Sign>, PeerError> {
    let mut a = Peer::create(
        group,
        "a",
        registry.0.join("a"),
        &["a"],
        Sign::default(),
        start,
    )?;
    a.share_snapshot_transfers(pool)?;
    assert!(matches!(
        a.share_snapshot_installs(pool),
        Err(PeerError::Invalid)
    ));
    assert!(matches!(
        a.share_snapshot_transfers(pool),
        Err(PeerError::Invalid)
    ));
    let now = start + Duration::from_secs(3);
    a.tick(now)?;
    let term = a.status()?.term;
    a.propose(now, term, b"Steve")?;
    a.snapshot(now)?;

    let mut b = Peer::join_as_learner(group, "b", registry.0.join("b"), Sign::default(), now)?;
    let read = a.read_membership(now, term)?;
    let current = a.check_membership(read)?.unwrap();
    let _change = a.add_voter(now, "b", &current)?;
    super::round(&mut a, &mut b, now)?;
    Ok(a)
}

#[test]
fn transfer_slot_outlives_both_handles() -> Result<(), PeerError> {
    let start = Instant::now();
    let limits = TransferLimits {
        jobs: 1,
        memory_bytes: 204 << 20,
        packet_copies: 2,
        turn: Duration::from_millis(500),
        shared_origin: Some(start),
    };
    for turn in [
        Duration::ZERO,
        Duration::from_nanos(1),
        Duration::from_secs(u64::MAX),
    ] {
        assert!(matches!(
            TransferPool::new(TransferLimits { turn, ..limits }),
            Err(PeerError::Invalid)
        ));
    }

    let pool = TransferPool::new(limits)?;
    let wrong = Registry::new();
    let mut late = wrong.create("a", &["a"], start + Duration::from_secs(1))?;
    assert!(matches!(
        late.share_snapshot_transfers(&pool),
        Err(PeerError::Invalid)
    ));
    let first = Registry::new();
    let second = Registry::new();
    let mut north = prepare_offer(&first, "north", start, &pool)?;
    let mut south = prepare_offer(&second, "south", start, &pool)?;
    assert_eq!(
        pool.usage()?.unwrap(),
        quorumkit::raft::TransferUsage::default()
    );

    let now = start + Duration::from_millis(3100);
    north.tick(now)?;
    let mut packets = north.take_requests()?;
    assert_eq!(packets.len(), 1);
    let packet = packets.pop().unwrap();
    north.complete(now, "b", packet.ticket, &[])?;
    drop(north);
    south.tick(now)?;
    assert!(south.take_requests()?.is_empty());
    assert_eq!(south.snapshot_transfers()?.encoded, 0);

    // Read from another thread. The five-byte district name, two peer
    // names, method, counts and term add 28 bytes to each image.
    let busy = thread::scope(|scope| scope.spawn(|| pool.usage()).join().unwrap())?.unwrap();
    let cost = 3 * packet.data.len() as u64 - 28;
    assert_eq!((busy.jobs, busy.bytes, busy.waiting), (1, cost, 1));

    // Only the transport owns the last packet reference now.
    thread::spawn(move || drop(packet)).join().unwrap();
    let next = pool.usage()?.unwrap();
    assert_eq!((next.jobs, next.bytes, next.waiting), (0, 0, 1));
    assert_eq!((next.peak_jobs, next.peak_bytes), (1, cost));
    drop(pool);
    south.tick(now + Duration::from_millis(100))?;
    assert_eq!(south.take_requests()?.len(), 1);
    assert_eq!(south.snapshot_transfers()?.encoded, 1);
    Ok(())
}

#[test]
fn replay_uses_the_voter_clock() -> Result<(), PeerError> {
    let registry = Registry::new();
    let start = Instant::now();
    let pool = SnapshotPool::new(start, limits())?;
    let opened = start + Duration::from_secs(1);
    let mut now = opened + Duration::from_secs(3);
    let mut a = registry.create("a", &["a"], opened)?;
    let rate = SnapshotRate {
        bytes_per_second: 4096,
        burst_bytes: 68 << 20,
    };
    assert!(matches!(
        a.pace_snapshot_transfers(SnapshotRate {
            burst_bytes: 4096,
            ..rate
        }),
        Err(PeerError::Invalid)
    ));
    a.pace_snapshot_transfers(rate)?;
    assert!(matches!(
        a.pace_snapshot_transfers(rate),
        Err(PeerError::Invalid)
    ));

    a.tick(now)?;
    let term = a.status()?.term;
    a.propose(now, term, b"Dave")?;
    a.snapshot(now)?;
    let edit = a.propose(now, term, b"Steve")?;
    let mut b = Peer::join_as_learner("registry", "b", registry.0.join("b"), Sign::default(), now)?;
    b.share_snapshot_installs(&TransferPool::new(TransferLimits {
        jobs: 1,
        memory_bytes: 204 << 20,
        packet_copies: 2,
        turn: Duration::from_millis(500),
        shared_origin: Some(now),
    })?)?;
    let read = a.read_membership(now, term)?;
    let current = a.check_membership(read)?.unwrap();
    let _change = a.add_voter(now, "b", &current)?;
    super::round(&mut a, &mut b, now)?;
    now += Duration::from_millis(100);
    a.tick(now)?;
    super::round(&mut a, &mut b, now)?;
    assert_eq!(b.installations()?.activated, 1);
    assert_eq!(b.state()?.name, b"Dave");

    let mut plan = request(now);
    plan.policy.max_log_entries = Some(1);
    plan.grace = Some(SnapshotGrace {
        max_delay: Duration::from_millis(250),
        max_log_bytes: 4096,
    });
    assert_eq!(
        skipped(pool.reserve(&mut a, now, plan)?),
        SnapshotSkip::Replay(now + Duration::from_millis(250))
    );
    now += Duration::from_millis(100);
    a.tick(now)?;
    super::round(&mut a, &mut b, now)?;
    assert_eq!(b.diagnostics()?.last_update, Some(edit));
    assert_eq!(b.state()?.name, b"Steve");
    assert_eq!(
        reserved(pool.reserve(&mut a, now, plan)?).index(),
        edit.index
    );
    Ok(())
}

#[test]
fn limits_and_deadlines() -> Result<(), PeerError> {
    let start = Instant::now();
    let now = start + Duration::from_secs(3);
    let pool = SnapshotPool::new(start, limits())?;
    let registry = Registry::new();
    let mut a = open(&registry, start + Duration::from_secs(1), now)?;
    let mut request = request(now);
    for (max_delay, max_log_bytes) in [
        (Duration::from_nanos(1), 4096),
        (Duration::MAX, 4096),
        (Duration::ZERO, 4096),
        (Duration::from_millis(50), 0),
    ] {
        request.grace = Some(SnapshotGrace {
            max_delay,
            max_log_bytes,
        });
        assert!(matches!(
            pool.reserve(&mut a, now, request),
            Err(PeerError::Invalid)
        ));
    }

    request.grace = Some(SnapshotGrace {
        max_delay: Duration::from_millis(50),
        max_log_bytes: 4096,
    });
    request.free_bytes = None;
    assert_eq!(
        skipped(pool.reserve(&mut a, now, request)?),
        SnapshotSkip::UnknownSpace
    );
    request.free_bytes = Some(1 << 20);
    request.minimum = 3;
    assert_eq!(
        skipped(pool.reserve(&mut a, now, request)?),
        SnapshotSkip::Behind
    );

    request.minimum = 2;
    request.policy.max_log_entries = None;
    request.policy.max_age = Some(Duration::from_millis(10));
    assert_eq!(
        skipped(pool.reserve(&mut a, now, request)?),
        SnapshotSkip::Wait(Some(now + Duration::from_millis(10)))
    );
    request.check = SnapshotCheck::Manual;
    let mut short = reserved(pool.reserve(&mut a, now, request)?);
    assert!(matches!(
        short.publish(&mut a, now, b"too large"),
        Err(PeerError::CaptureLimit { bytes: 9, limit: 8 })
    ));
    drop(short);
    let mut late = reserved(pool.reserve(&mut a, now, request)?);
    assert_eq!(late.publish(&mut a, request.deadline, b"Steve")?, None);
    drop(late);
    assert!(a.latest_snapshot_save()?.is_none());
    assert_eq!(
        skipped(pool.reserve(&mut a, request.deadline, request)?),
        SnapshotSkip::Expired
    );
    Ok(())
}

#[test]
fn failed_publication() -> Result<(), PeerError> {
    let start = Instant::now();
    let now = start + Duration::from_secs(3);
    let pool = SnapshotPool::new(start, limits())?;
    let registry = Registry::new();
    let mut a = open(&registry, start, now)?;
    let mut job = reserved(pool.reserve(&mut a, now, request(now))?);
    drop(pool);
    std::fs::create_dir(registry.0.join("a/quorumkit/image")).unwrap();
    assert!(matches!(
        job.publish(&mut a, now, b"Steve"),
        Err(PeerError::Stopped)
    ));
    let save = a.latest_snapshot_save()?.unwrap();
    assert_eq!(save.result, SaveResult::Unchanged);
    assert_eq!(save.trigger, SnapshotAction::Entries);
    assert!(a.diagnostics()?.stopped);
    Ok(())
}
