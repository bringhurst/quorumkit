//! Can a new learner recover Steve and see Shirley with the other four?

use quorumkit::raft::{
    CommitPosition, Entry, LogPosition, Membership, Peer, PeerError, SaveResult, SnapshotAction,
    SnapshotAdmission, SnapshotCheck, SnapshotLimits, SnapshotPolicy, SnapshotPool,
    SnapshotRequest, SnapshotSkip, StateMachine, TransferLimits, TransferPool,
};
use std::error::Error;
use std::path::Path;
use std::time::{Duration, Instant};
use std::{env, io};

const WAIT: Duration = Duration::from_millis(50);
const IMAGE_SIZE: usize = 64 * 1024 * 1024;

#[derive(Default)]
struct Edits<const PADDED: bool>(Vec<String>);

impl<const PADDED: bool> StateMachine for Edits<PADDED> {
    const SNAPSHOT_FORMAT: Option<&'static str> = Some(if PADDED { "padded/1" } else { "names/1" });

    fn apply(&mut self, entry: Entry<'_>) -> io::Result<()> {
        let name = std::str::from_utf8(entry.data).map_err(io::Error::other)?;
        self.0.push(name.to_owned());
        Ok(())
    }

    fn snapshot(&self) -> io::Result<Vec<u8>> {
        let mut bytes = self.0.concat().into_bytes();
        if PADDED {
            assert_eq!(bytes, b"Steve");
            bytes.resize(IMAGE_SIZE, 0);
        }
        Ok(bytes)
    }

    fn prepare_restore(&self, image: Entry<'_>) -> io::Result<Self> {
        assert!(self.0.is_empty());
        if PADDED {
            assert_eq!(image.position.index, 2);
            assert_eq!(image.data.len(), IMAGE_SIZE);
            assert!(image.data.starts_with(b"Steve"));
            assert!(image.data[5..].iter().all(|byte| *byte == 0));
            return Ok(Self(vec![String::from("Steve")]));
        }
        assert_eq!(image.position.index, 20);

        let text = std::str::from_utf8(image.data).map_err(io::Error::other)?;
        Ok(Self(vec![text.to_owned()]))
    }
}

// Both image formats use the same allowance. Refuse the low reading
// before the worker can allocate or fill the 64 MiB state buffer.
fn capture<const PADDED: bool>(
    peer: &mut Peer<Edits<PADDED>>,
    term: u64,
) -> Result<(), Box<dyn Error>> {
    peer.pace_snapshot_transfers(quorumkit::raft::SnapshotRate {
        bytes_per_second: 8 << 20,
        burst_bytes: 68 << 20,
    })?;
    peer.share_snapshot_transfers(&TransferPool::new(TransferLimits {
        jobs: 1,
        memory_bytes: 476 << 20,
        packet_copies: 6,
        turn: Duration::from_millis(500),
        shared_origin: None,
    })?)?;

    let index = if PADDED { 2 } else { 20 };
    let now = Instant::now();
    let pool = SnapshotPool::new(
        now,
        SnapshotLimits {
            jobs: 1,
            memory_bytes: 512 << 20,
            staging_bytes: 68 << 20,
            reserve_bytes: 16 << 20,
            pace: None,
        },
    )?;
    let mut request = SnapshotRequest {
        policy: SnapshotPolicy {
            max_log_entries: Some(index),
            ..SnapshotPolicy::default()
        },
        check: SnapshotCheck::Routine,
        max_state_bytes: IMAGE_SIZE as u64,
        host_bytes: 128 << 20,
        growth_bytes: 8 << 20,
        block_bytes: 4096,
        minimum: index,
        deadline: now + Duration::from_secs(9),
        free_bytes: Some(16 << 20),
        grace: None,
    };
    assert!(matches!(
        pool.reserve(peer, now, request)?,
        SnapshotAdmission::Skipped(SnapshotSkip::Reserve)
    ));

    request.free_bytes = Some(128 << 20);
    {
        let SnapshotAdmission::Reserved(mut job) = pool.reserve(peer, Instant::now(), request)?
        else {
            return Err("expected space for the full stage".into());
        };
        assert_eq!(job.trigger(), SnapshotAction::Entries);
        assert_eq!(job.index(), index);
        let state = peer.state()?.snapshot()?;
        assert_eq!(
            job.publish(peer, Instant::now(), &state)?,
            Some(LogPosition { term, index })
        );
    }
    assert!(
        matches!(pool.reserve(peer, Instant::now(), request)?, SnapshotAdmission::Skipped(SnapshotSkip::Unchanged(Some(base))) if base == index)
    );
    Ok(())
}

fn check_image<const PADDED: bool>(
    peer: &mut Peer<Edits<PADDED>>,
    term: u64,
    restored: bool,
) -> Result<(), PeerError> {
    let cut = LogPosition {
        term,
        index: if PADDED { 2 } else { 20 },
    };
    let gus = LogPosition {
        term,
        index: if PADDED { 6 } else { 21 },
    };
    let view = peer.diagnostics()?;
    let log = view.log.unwrap();
    assert!(!view.stopped && !view.needs_drain && view.image.is_none());
    assert_eq!(log.snapshot, Some(cut));
    assert_eq!(log.first_index, cut.index + 1);
    assert!(log.tip.unwrap().index >= log.committed && log.committed >= log.applied);
    assert!(log.applied >= gus.index);
    assert_eq!(view.last_restore, restored.then_some(cut));
    assert_eq!(view.last_update, Some(gus));

    let bytes = if PADDED { 121 } else { 27 };
    let limits = quorumkit::raft::SnapshotPolicy {
        max_log_bytes: Some(bytes),
        ..Default::default()
    };
    let plan = peer.plan_snapshot(
        Instant::now(),
        limits,
        quorumkit::raft::SnapshotCheck::Routine,
    )?;
    assert!(plan.due());
    assert_eq!(plan.action, quorumkit::raft::SnapshotAction::Bytes);
    assert!(plan.usage.applied >= gus.index);
    assert_eq!(plan.usage.latest_change, Some(gus.index));
    assert_eq!(
        plan.usage.since_snapshot.entries,
        plan.usage.applied - cut.index
    );
    assert_eq!(
        plan.usage.since_snapshot.bytes,
        Some(bytes + 24 * (plan.usage.applied - gus.index))
    );

    let seen = peer.installations()?;
    assert_eq!(seen.reopened + seen.activated, u64::from(restored));
    assert_eq!(seen.validated, seen.published);
    assert_eq!(seen.published, seen.ready);
    assert_eq!(seen.ready, seen.activated);
    if seen.activated != 0 {
        assert_eq!(seen.cut, Some(cut));
        assert_eq!(seen.first_index, Some(1));
        assert_eq!(
            seen.publication,
            quorumkit::raft::InstallPublication::Published
        );
        assert_eq!(seen.through, quorumkit::raft::InstallStep::LoadReturned);
        assert_eq!(seen.offers, 1 + seen.covered);
        assert_eq!(seen.image_bytes, seen.offers * (IMAGE_SIZE as u64 + 66));
    }

    let sent = peer.snapshot_transfers()?;
    assert!(!sent.saturated && sent.outstanding == 0);
    assert_eq!(sent.replies + sent.no_reply, sent.encoded);
    if PADDED && !restored {
        assert_eq!(sent.latest, Some(cut));
        assert_eq!(sent.encoded, sent.retries + 1);
        assert!(sent.replies > 0);
        assert_eq!(sent.peak_request_bytes, IMAGE_SIZE as u64 + 97);
        assert_eq!(sent.request_bytes, sent.encoded * (IMAGE_SIZE as u64 + 97));
        assert_eq!(sent.retry_bytes, sent.retries * (IMAGE_SIZE as u64 + 97));
    } else {
        assert_eq!((sent.encoded, sent.latest), (0, None));
    }

    let batch = peer.take_snapshot_saves()?;
    assert_eq!(batch.dropped, 0);
    assert_eq!(batch.records.len(), usize::from(!restored));
    assert_eq!(peer.latest_snapshot_save()?, batch.records.first().copied());
    if let Some(save) = batch.records.first() {
        assert_eq!(save.result, SaveResult::Complete);
        assert_eq!(save.trigger, SnapshotAction::Entries);
        assert_eq!(save.cut, Some(cut));
        assert_eq!(
            save.state_bytes,
            if PADDED { IMAGE_SIZE as u64 } else { 12 }
        );
        assert_eq!(
            save.image_bytes,
            if PADDED { IMAGE_SIZE as u64 + 66 } else { 77 }
        );
    }
    Ok(())
}

fn membership(peer: &mut Peer<impl StateMachine>, term: u64) -> Result<Membership, PeerError> {
    let read = peer.read_membership(Instant::now(), term)?;
    loop {
        if let Some(view) = peer.check_membership(read)? {
            assert!(view.is_stable());
            println!(
                "{} {} {} {} {}",
                view.group,
                view.term,
                view.configuration_index,
                view.applied,
                view.voters.concat()
            );
            return Ok(view);
        }

        peer.step(WAIT)?;
    }
}

enum Edit {
    Add,
    Remove,
}

fn change(
    peer: &mut Peer<impl StateMachine>,
    term: u64,
    edit: Edit,
    names: &[&str],
) -> Result<(), PeerError> {
    for name in names {
        let approved = membership(peer, term)?;
        let change = match edit {
            Edit::Add => peer.add_voter(Instant::now(), name, &approved)?,
            Edit::Remove => peer.remove_voter(Instant::now(), name, &approved)?,
        };

        loop {
            if let Some(reply) = peer.check_change(change)? {
                let position = reply.position;
                println!("{} {} {}", reply.group, position.term, position.index);
                break;
            }

            peer.step(WAIT)?;
        }

        // The original approval for E leaves D out.
        if matches!(edit, Edit::Add) && *name == "d" {
            assert!(matches!(
                peer.add_voter(Instant::now(), "e", &approved),
                Err(PeerError::StaleMembership)
            ));
            println!("stale abc");
        }
    }

    Ok(())
}

fn main() -> Result<(), Box<dyn Error>> {
    let args: Vec<_> = env::args().collect();
    if matches!(args.get(1).map(String::as_str), Some("transfer" | "replay")) {
        run::<true>(&args)
    } else {
        run::<false>(&args)
    }
}

fn run<const PADDED: bool>(args: &[String]) -> Result<(), Box<dyn Error>> {
    let [_, phase, local, log, keys, running, last @ ..] = args else {
        return Err("expected phase, peer, log, keys and run file".into());
    };

    let reopen = matches!(phase.as_str(), "reopen" | "snapshot" | "restore" | "replay");
    let leader = local == "a";
    let edits = Edits::<PADDED>::default();
    let now = Instant::now();
    let mut peer = if reopen {
        Peer::reopen("registry", local, log, edits, now)?
    } else if leader {
        Peer::create("registry", local, log, &["a"], edits, now)?
    } else {
        Peer::join_as_learner("registry", local, log, edits, now)?
    };

    let stages = TransferPool::new(TransferLimits {
        jobs: 1,
        memory_bytes: 476 << 20,
        packet_copies: 6,
        turn: Duration::from_millis(500),
        shared_origin: None,
    })?;
    if !leader && !reopen {
        peer.share_snapshot_installs(&stages)?;
    }

    peer.connect(keys, Duration::from_millis(if PADDED { 9000 } else { 500 }))?;
    if reopen {
        let [group, term, index, ..] = last else {
            return Err("expected group, term and index".into());
        };
        let committed = CommitPosition {
            group: group.clone(),
            position: LogPosition {
                term: term.parse()?,
                index: index.parse()?,
            },
        };

        loop {
            if let Some(state) = peer.read_at_least(&committed)? {
                let edits = state.0.concat();
                if matches!(phase.as_str(), "restore" | "replay") {
                    assert_eq!(peer.installations()?.reopened, 1);
                    check_image(&mut peer, committed.position.term, true)?;
                }
                println!("{edits}");
                if phase == "replay" {
                    while Path::new(running).try_exists()? {
                        peer.step(WAIT)?;
                    }
                    return Ok(());
                }
                if phase == "restore" {
                    return Ok(());
                }
                break;
            }
            peer.step(WAIT)?;
        }
    }

    let mut term = 0;
    if leader {
        while !peer.status()?.leader_ready {
            peer.step(WAIT)?;
        }

        term = peer.status()?.term;
        if PADDED {
            peer.propose(Instant::now(), term, b"Steve")?;
            capture(&mut peer, term)?;
            peer.propose(Instant::now(), term, b"Shirley")?;
            change(&mut peer, term, Edit::Add, &["b"])?;
            membership(&mut peer, term)?;
            peer.propose(Instant::now(), term, b"Gus")?;
        } else if reopen {
            let disk = last.get(3).ok_or("expected B's directory")?;
            membership(&mut peer, term)?.retire("b", disk)?;

            if phase == "snapshot" {
                capture(&mut peer, term)?;
            }

            peer.propose(Instant::now(), term, b"Gus")?;
        } else {
            peer.propose(Instant::now(), term, b"Steve")?;
            change(&mut peer, term, Edit::Add, &["b", "c", "d", "e"])?;
            peer.propose(Instant::now(), term, b"Shirley")?;
        }
    }

    let expected = if reopen || PADDED { 3 } else { 2 };
    while peer.state()?.0.len() < expected {
        peer.step(WAIT)?;
    }

    if PADDED || phase == "snapshot" {
        assert_eq!(peer.installations()?.reopened, 0);
        check_image(&mut peer, if PADDED { 2 } else { term }, !leader)?;
    }
    if !leader && !reopen {
        let usage = stages.usage()?.unwrap();
        let bytes = IMAGE_SIZE + 66 + 6 * (IMAGE_SIZE + 97);
        assert_eq!((usage.jobs, usage.bytes, usage.waiting), (0, 0, 0));
        assert_eq!(usage.peak_jobs, u64::from(PADDED));
        assert_eq!(usage.peak_bytes, if PADDED { bytes as u64 } else { 0 });
    }

    println!("{}", peer.state()?.0.concat());
    if reopen {
        return Ok(());
    }

    let marker = Path::new(if leader && !PADDED { phase } else { running });
    while marker.try_exists()? {
        peer.step(WAIT)?;
    }

    if leader && !PADDED {
        change(&mut peer, term, Edit::Remove, &["e", "d", "c", "b"])?;
        membership(&mut peer, term)?;
    }
    Ok(())
}
