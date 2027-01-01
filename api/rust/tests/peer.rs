//! A asks B to save an edit. Pull the plug before B learns the commit.
//! Will the front desk apply the entry on restart? See Raft, section 5.3.

#![cfg(feature = "raft-peer")]

#[path = "peer/capture.rs"]
mod capture;

use quorumkit::raft::{
    Backup, BackupError, BackupOptions, CommitPosition, Entry, LogPosition, Peer, PeerError,
    Request, SaveResult, SeedCheck, SeedError, SeedMode, SeedOptions, StateMachine, WriteOutcome,
    restore_seed,
};
use std::cell::Cell;
use std::collections::HashMap;
use std::os::unix::fs::DirBuilderExt;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::path::PathBuf;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::{Duration, Instant};
use std::{env, fs, io};

struct Registry(PathBuf);

impl Registry {
    fn new() -> Self {
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let id = NEXT.fetch_add(1, Ordering::Relaxed);
        let root = env::temp_dir().join(format!("raft registry {}-{id}", std::process::id()));
        fs::DirBuilder::new().mode(0o700).create(&root).unwrap();
        Self(root)
    }

    fn create(&self, local: &str, voters: &[&str], now: Instant) -> Result<Peer<Sign>, PeerError> {
        Peer::create(
            "registry",
            local,
            self.0.join(local),
            voters,
            Sign::default(),
            now,
        )
    }

    fn reopen(&self, local: &str, now: Instant) -> Result<Peer<Sign>, PeerError> {
        Peer::reopen("registry", local, self.0.join(local), Sign::default(), now)
    }
}

impl Drop for Registry {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}

#[derive(Default)]
struct Sign {
    name: Vec<u8>,
    edits: Vec<LogPosition>,
    restored: Option<LogPosition>,
}

impl StateMachine for Sign {
    const SNAPSHOT_FORMAT: Option<&'static str> = Some("sign/1");

    fn apply(&mut self, entry: Entry<'_>) -> io::Result<()> {
        self.edits.push(entry.position);
        self.name = entry.data.to_vec();
        Ok(())
    }

    fn snapshot(&self) -> io::Result<Vec<u8>> {
        Ok(self.name.clone())
    }

    fn prepare_restore(&self, image: Entry<'_>) -> io::Result<Self> {
        Ok(Self {
            name: image.data.to_vec(),
            restored: Some(image.position),
            edits: Vec::new(),
        })
    }
}

#[test]
fn reject_invalid_arguments_before_creating_the_directory() -> Result<(), PeerError> {
    let registry = Registry::new();
    let now = Instant::now();
    let long = "🪿".repeat(65);

    for roster in [
        &[][..],
        &["a", "a"],
        &["b"],
        &["a", "b\0c"],
        &["a", &long],
        &["a"; 513],
    ] {
        assert!(matches!(
            registry.create("a", roster, now),
            Err(PeerError::Invalid)
        ));
    }

    let bad_path = Peer::create("registry", "a", "bad\0path", &["a"], Sign::default(), now);
    assert!(matches!(bad_path, Err(PeerError::Invalid)));
    assert_eq!(fs::read_dir(&registry.0).unwrap().count(), 0);

    let mut a = registry.create("a", &["a"], now)?;
    assert!(matches!(
        a.tick(now - Duration::from_secs(1)),
        Err(PeerError::Invalid)
    ));
    assert!(matches!(
        a.propose(now, 1, b"Steve"),
        Err(PeerError::NotLeader)
    ));

    a.tick(a.status()?.deadline)?;
    assert!(matches!(a.tick(now), Err(PeerError::Invalid)));
    assert!(a.status()?.leader_ready);
    Ok(())
}

#[test]
fn connect_before_the_first_event() -> Result<(), PeerError> {
    let registry = Registry::new();
    let mut a = registry.create("a", &["a"], Instant::now())?;
    assert!(matches!(a.step(Duration::ZERO), Err(PeerError::Invalid)));
    assert!(matches!(a.step(Duration::MAX), Err(PeerError::Invalid)));

    for timeout in [
        Duration::ZERO,
        Duration::from_nanos(1),
        Duration::from_secs(61),
    ] {
        assert!(matches!(
            a.connect(&registry.0, timeout),
            Err(PeerError::Invalid)
        ));
    }

    let timeout = Duration::from_millis(500);
    assert!(matches!(
        a.connect("a\0b", timeout),
        Err(PeerError::Invalid)
    ));
    assert!(matches!(
        a.connect(registry.0.join("missing"), timeout),
        Err(PeerError::Configuration | PeerError::TransportUnavailable)
    ));

    a.tick(a.status()?.deadline)?;
    assert!(matches!(
        a.connect(&registry.0, timeout),
        Err(PeerError::Invalid)
    ));
    assert!(a.status()?.leader_ready);
    Ok(())
}

#[test]
fn plan_a_cut_without_moving_the_clock() -> Result<(), PeerError> {
    use quorumkit::raft::{LogSize, SnapshotAction, SnapshotCheck, SnapshotPolicy};

    let registry = Registry::new();
    let start = Instant::now();
    let mut a = registry.create("a", &["a"], start)?;
    let now = a.status()?.deadline;
    a.tick(now)?;
    let term = a.status()?.term;
    let cut = a.propose(now, term, b"41:7")?;
    a.snapshot(now)?;
    let fee = a.propose(now, term, b"42:2")?;
    let policy = SnapshotPolicy {
        max_log_bytes: Some(28),
        max_age: Some(Duration::from_millis(10)),
        min_gap: 2,
        ..SnapshotPolicy::default()
    };

    let due = now + Duration::from_millis(10);
    let plan = a.plan_snapshot(now, policy, SnapshotCheck::Routine)?;
    assert!(!plan.due());
    assert_eq!(plan.deadline, Some(due));
    assert_eq!(plan.usage.oldest, Some(now));
    assert_eq!(
        plan.usage.since_snapshot,
        LogSize {
            entries: 1,
            bytes: Some(28)
        }
    );
    let elapsed = a.plan_snapshot(due, policy, SnapshotCheck::Routine)?;
    assert!(elapsed.due());
    assert_eq!(elapsed.action, SnapshotAction::Age);
    assert_eq!(elapsed.usage, plan.usage);
    assert!(a.plan_snapshot(now, policy, SnapshotCheck::Pressure)?.due());
    for age in [Duration::ZERO, Duration::from_nanos(1), Duration::MAX] {
        let invalid = SnapshotPolicy {
            max_age: Some(age),
            ..policy
        };
        assert!(matches!(
            a.plan_snapshot(now, invalid, SnapshotCheck::Routine),
            Err(PeerError::Invalid)
        ));
    }
    assert_eq!(a.latest_snapshot_save()?.unwrap().cut, Some(cut));
    drop(a);

    let mut back = registry.reopen("a", start)?;
    let waiting = back.plan_snapshot(start, policy, SnapshotCheck::Routine)?;
    assert_eq!(
        waiting.usage.waiting,
        LogSize {
            entries: 1,
            bytes: Some(28)
        }
    );
    assert_eq!(waiting.usage.latest_change, None);
    let election = back.status()?.deadline;
    back.tick(election)?;
    let recovered = back.plan_snapshot(election, policy, SnapshotCheck::Routine)?;
    assert_eq!(recovered.action, SnapshotAction::Recovered);
    assert_eq!(recovered.usage.latest_change, Some(fee.index));
    assert_eq!(recovered.usage.oldest, None);
    assert_eq!(recovered.usage.since_snapshot.bytes, Some(52));
    assert!(back.latest_snapshot_save()?.is_none());
    Ok(())
}

#[test]
fn snapshot_state_sizes() -> Result<(), PeerError> {
    const LIMIT: usize = 64 * 1024 * 1024;

    // Vary the encoding size independently of the total. Every command
    // adds one. The empty image represents the initial zero.
    #[derive(Default)]
    struct Book {
        total: u8,
        size: Cell<usize>,
    }

    impl StateMachine for Book {
        const SNAPSHOT_FORMAT: Option<&'static str> = Some("totals/1");

        fn apply(&mut self, entry: Entry<'_>) -> io::Result<()> {
            assert_eq!(entry.data, b"1");
            self.total += 1;
            Ok(())
        }

        fn snapshot(&self) -> io::Result<Vec<u8>> {
            Ok(vec![self.total; self.size.get()])
        }

        fn prepare_restore(&self, image: Entry<'_>) -> io::Result<Self> {
            assert_eq!(image.position.index, 4);
            assert_eq!(image.data.len(), LIMIT);
            assert!(image.data.iter().all(|byte| *byte == 3));
            Ok(Self {
                total: 3,
                size: Cell::new(LIMIT),
            })
        }
    }

    let registry = Registry::new();
    let mut a = Peer::create(
        "fees",
        "a",
        &registry.0,
        &["a"],
        Book::default(),
        Instant::now(),
    )?;
    let now = a.status()?.deadline;
    a.tick(now)?;
    let term = a.status()?.term;
    for size in [0, 1, LIMIT - 1, LIMIT] {
        a.state()?.size.set(size);
        a.snapshot(now)?;
        a.propose(now, term, b"1")?;
    }

    for size in [LIMIT + 1, 68 * 1024 * 1024] {
        a.state()?.size.set(size);
        let error = a.snapshot(now).unwrap_err();
        assert!(matches!(error, PeerError::SnapshotTooLarge(n) if n == size));
        assert_eq!(
            error.to_string(),
            format!("Snapshot state: {size} bytes, limit {LIMIT}")
        );
        assert_eq!(a.state()?.total, 4);
    }
    let last = a.propose(now, term, b"1")?;
    assert_eq!(last.index, 6);
    assert_eq!(a.state()?.total, 5);
    let batch = a.take_snapshot_saves()?;
    assert_eq!(batch.records.len(), 6);
    assert_eq!(batch.dropped, 0);
    let saved = batch.records[3];
    assert_eq!(saved.result, SaveResult::Complete);
    assert_eq!(saved.cut, Some(LogPosition { term, index: 4 }));
    assert_eq!(saved.state_bytes, LIMIT as u64);
    assert!(saved.image_bytes > saved.state_bytes);
    assert!(saved.elapsed >= saved.encode + saved.publish);
    assert!(a.take_snapshot_saves()?.records.is_empty());
    assert_eq!(a.latest_snapshot_save()?, Some(batch.records[5]));
    assert_eq!(batch.records[5].result, SaveResult::TooLarge);
    drop(a);

    let mut back = Peer::reopen("fees", "a", &registry.0, Book::default(), now)?;
    assert_eq!(back.state()?.total, 3);
    assert_eq!(back.latest_snapshot_save()?, None);
    back.tick(back.status()?.deadline)?;
    assert_eq!(back.state()?.total, 5);
    assert_eq!(back.progress().last_update, Some(last));
    let replayed = back.diagnostics()?;
    assert!(!replayed.stopped && !replayed.needs_drain);
    assert_eq!(replayed.last_restore.unwrap().index, 4);
    assert_eq!(replayed.log.unwrap().first_index, 5);
    assert_eq!(replayed.last_update, Some(last));
    Ok(())
}

#[test]
fn resume_a_seed_after_the_decoder_panics() {
    let registry = Registry::new();
    let root = registry.0.join("restore");
    let request = |decision| SeedOptions {
        workspace: &root,
        owner: "alice",
        generation: 5,
        decision,
        group: "fees-east",
        local: "a",
        snapshot_format: "receipts/1",
        workspace_bytes: 256 << 20,
        reserve_bytes: 1 << 20,
    };
    let accept = |_: SeedCheck, bytes: &[u8]| bytes == [2, 41, 7, 7, 42, 2, 9];
    let wrong = [0; 64];
    assert!(matches!(
        restore_seed(request(&wrong), SeedMode::Create, accept),
        Err(SeedError::Unavailable | SeedError::Review)
    ));
    assert!(!root.exists());

    let Some(worker) = env::var_os("QUORUMKIT_SEED_FIXTURE") else {
        return;
    };
    let status = std::process::Command::new(worker)
        .arg("--prepare")
        .arg(&registry.0)
        .status()
        .unwrap();
    assert!(status.success() && !registry.0.join("site").exists());
    let ticket: [u8; 64] = fs::read(registry.0.join("ticket"))
        .unwrap()
        .try_into()
        .unwrap();
    assert_eq!(
        restore_seed(request(&wrong), SeedMode::Create, accept),
        Err(SeedError::Review)
    );
    assert_eq!(
        restore_seed(request(&ticket), SeedMode::Create, |_, _| false),
        Err(SeedError::Application(SeedCheck::Source))
    );
    assert!(!root.join("import").exists());

    // A panic must drop the native job before a fresh attempt can open
    // the workspace. The private image cannot become a public voter yet.
    let refusal = catch_unwind(|| {
        restore_seed(request(&ticket), SeedMode::Create, |phase, bytes| {
            if phase == SeedCheck::Reopened {
                panic!("application refused the reopened book");
            }
            accept(phase, bytes)
        })
    });
    assert!(refusal.is_err() && root.join("building/quorumkit/image").exists());
    assert!(!root.join("seed").exists());
    assert_eq!(
        restore_seed(request(&ticket), SeedMode::Create, accept),
        Err(SeedError::Review)
    );

    let receipt = restore_seed(request(&ticket), SeedMode::Resume, accept).unwrap();
    assert_eq!(receipt.source.group, "fees");
    assert_eq!(receipt.source.position, LogPosition { term: 8, index: 21 });
    assert_eq!(receipt.target.group, "fees-east");
    assert_eq!(receipt.target.position, LogPosition { term: 2, index: 1 });
    assert_eq!(
        restore_seed(request(&ticket), SeedMode::Resume, accept),
        Ok(receipt)
    );
}

#[test]
fn pin_a_snapshot_then_close_the_voter() -> Result<(), Box<dyn std::error::Error>> {
    let registry = Registry::new();
    let queue = registry.0.join("queue");
    fs::DirBuilder::new().mode(0o700).create(&queue)?;
    let reserve = |queue_bytes| {
        Backup::reserve(BackupOptions {
            spool: &queue,
            instance: "registry-2026",
            job: "first",
            group: "registry",
            snapshot_format: "sign/1",
            minimum_index: 2,
            queue_bytes,
            reserve_bytes: 64 * 1024 * 1024,
        })
    };
    let limit = 256 * 1024 * 1024;
    let mut job = match reserve(limit) {
        Err(BackupError::Unavailable) => {
            assert_eq!(fs::read_dir(&queue)?.count(), 0);
            return Ok(());
        }
        result => result?,
    };
    assert!(matches!(reserve(limit), Err(BackupError::Busy)));
    let mut voter = registry.create("a", &["a"], Instant::now())?;
    assert_eq!(job.pin(&mut voter)?, None);
    drop(job);
    assert!(matches!(reserve(1), Err(BackupError::Full)));

    let now = voter.status()?.deadline;
    voter.tick(now)?;
    let term = voter.status()?.term;
    let position = voter.propose(now, term, b"Steve")?;
    voter.snapshot(now)?;
    let source = registry.0.join("a/quorumkit/image");
    let first = fs::read(&source)?;
    let mut job = reserve(limit)?;
    assert_eq!(job.pin(&mut voter)?, Some(position));
    assert_eq!(job.pin(&mut voter), Err(BackupError::Invalid));

    voter.propose(now, term, b"Shirley")?;
    voter.snapshot(now)?;
    assert_ne!(fs::read(source)?, first);
    drop(voter);
    fs::remove_dir_all(registry.0.join("a"))?;
    std::thread::spawn(move || job.finish()).join().unwrap()?;
    assert_eq!(fs::read(queue.join("first/image"))?, first);
    assert!(queue.join("first/ready").is_file());
    assert!(matches!(reserve(limit), Err(BackupError::Exists)));
    Ok(())
}

#[test]
fn snapshot_and_directory_ownership() -> Result<(), PeerError> {
    let registry = Registry::new();
    let start = Instant::now();
    let mut a = registry.create("a", &["a"], start)?;
    assert!(matches!(registry.reopen("a", start), Err(PeerError::Open)));

    let now = a.status()?.deadline;
    a.tick(now)?;
    let term = a.status()?.term;
    assert!(matches!(
        a.propose(now, term - 1, b""),
        Err(PeerError::NotLeader)
    ));

    let empty = a.propose(now, term, b"")?;
    let edit = a.propose(now, term, b"S\0\xff")?;
    assert_eq!(a.state()?.edits, [empty, edit]);
    assert_eq!(a.status()?.committed, edit.index);
    a.snapshot(now)?;
    drop(a);

    assert!(matches!(
        registry.create("a", &["a"], now),
        Err(PeerError::Open)
    ));

    let wrong = Peer::reopen("registry", "b", registry.0.join("a"), Sign::default(), now);
    assert!(matches!(wrong, Err(PeerError::Open)));

    let missing = Peer::reopen("registry", "a", registry.0.join("a"), Broken, now);
    assert!(matches!(missing, Err(PeerError::Open)));

    // A matching format gets as far as the application. Preserve its
    // error and release the store before trying the working reader.
    struct FailedReader;
    impl StateMachine for FailedReader {
        const SNAPSHOT_FORMAT: Option<&'static str> = Sign::SNAPSHOT_FORMAT;

        fn apply(&mut self, _: Entry<'_>) -> io::Result<()> {
            panic!("replayed a command before restoring the sign")
        }

        fn prepare_restore(&self, _: Entry<'_>) -> io::Result<Self> {
            Err(io::Error::other("cannot restore sign"))
        }
    }
    let failed = Peer::reopen("registry", "a", registry.0.join("a"), FailedReader, now);
    assert!(matches!(failed, Err(PeerError::Application(_))));

    let mut reopened = registry.reopen("a", now)?;
    assert_eq!(reopened.state()?.restored, Some(edit));
    assert_eq!(reopened.progress().last_update, Some(edit));
    let active = reopened.diagnostics()?;
    assert_eq!(active.last_restore, Some(edit));
    assert_eq!(active.log.unwrap().snapshot, Some(edit));
    assert_eq!(active.image_step, quorumkit::raft::ImageStep::Idle);
    assert!(reopened.state()?.edits.is_empty());

    // Restoring the last edit covers the earlier empty command too.
    for position in [empty, edit] {
        let commit = CommitPosition {
            group: "registry".into(),
            position,
        };
        assert_eq!(
            reopened.read_at_least(&commit)?.unwrap().restored,
            Some(edit)
        );
    }
    assert_eq!(reopened.state()?.name, b"S\0\xff");
    assert_eq!(reopened.status()?.applied, edit.index);
    drop(reopened);

    fs::write(registry.0.join("a/quorumkit/identity.v1"), b"bad").unwrap();
    assert!(matches!(registry.reopen("a", now), Err(PeerError::Open)));
    assert!(matches!(
        registry.create("a", &["a"], now),
        Err(PeerError::Open)
    ));
    Ok(())
}

// The election replays both fees in one event. A failed callback leaves
// the last successful position in its original term, even after close.
#[test]
fn stop_above_snapshot() -> Result<(), PeerError> {
    struct Book {
        total: u8,
        refuse: u8,
    }

    impl StateMachine for Book {
        const SNAPSHOT_FORMAT: Option<&'static str> = Some("fees/1");

        fn apply(&mut self, fee: Entry<'_>) -> io::Result<()> {
            if fee.data == [self.refuse] {
                return Err(io::Error::other("cannot load fee"));
            }
            self.total += fee.data[0];
            Ok(())
        }

        fn snapshot(&self) -> io::Result<Vec<u8>> {
            Ok(vec![self.total])
        }

        fn prepare_restore(&self, image: Entry<'_>) -> io::Result<Self> {
            if image.data == [self.refuse] {
                return Err(io::Error::other("cannot load book"));
            }
            Ok(Self {
                total: image.data[0],
                refuse: self.refuse,
            })
        }
    }

    let registry = Registry::new();
    let path = registry.0.join("a");
    let start = Instant::now();
    let book = |refuse| Book { total: 0, refuse };
    let (cut, first, second) = {
        let mut a = Peer::create("fees", "a", &path, &["a"], book(0), start)?;
        let now = a.status()?.deadline;
        a.tick(now)?;
        let term = a.status()?.term;
        let cut = a.propose(now, term, &[7])?;
        a.snapshot(now)?;
        let first = a.propose(now, term, &[2])?;
        let second = a.propose(now, term, &[1])?;
        assert_eq!(a.state()?.total, 10);
        (cut, first, second)
    };

    let reopen = |fee| Peer::reopen("fees", "a", &path, book(fee), start);
    assert!(matches!(reopen(7), Err(PeerError::Application(_))));
    for (fee, expected) in [(2, cut), (1, first)] {
        let mut a = reopen(fee)?;
        assert_eq!(a.state()?.total, 7);
        assert!(matches!(
            a.tick(a.status()?.deadline),
            Err(PeerError::Application(_))
        ));
        let view = a.diagnostics()?;
        assert!(view.stopped && view.needs_drain);
        assert!(view.log.unwrap().applied >= second.index);
        assert_eq!(view.last_restore, Some(cut));
        assert_eq!(a.installations()?.reopened, 1);
        assert_eq!(view.last_update, Some(expected));
        assert_eq!(a.progress().last_update, Some(expected));
    }

    let mut back = reopen(0)?;
    back.tick(back.status()?.deadline)?;
    assert_eq!(back.state()?.total, 10);
    assert_eq!(back.diagnostics()?.last_update, Some(second));
    Ok(())
}

#[test]
fn failed_snapshot_publication_stops_the_voter() -> Result<(), PeerError> {
    let registry = Registry::new();
    let mut a = registry.create("a", &["a"], Instant::now())?;
    let now = a.status()?.deadline;
    a.tick(now)?;
    let edit = a.propose(now, a.status()?.term, b"Steve")?;

    fs::create_dir(registry.0.join("a/quorumkit/image")).unwrap();
    assert!(matches!(a.snapshot(now), Err(PeerError::Stopped)));
    assert_eq!(a.progress().group, "registry");
    assert_eq!(a.progress().last_update, Some(edit));
    let failed = a.diagnostics()?;
    assert!(failed.stopped && failed.log.unwrap().snapshot.is_none());
    let last = a.latest_snapshot_save()?.unwrap();
    assert_eq!(last.result, SaveResult::Unchanged);
    assert_eq!(last.cut, Some(edit));
    assert_eq!(a.take_snapshot_saves()?.records, [last]);
    assert!(a.take_snapshot_saves()?.records.is_empty());
    assert_eq!(a.latest_snapshot_save()?, Some(last));
    assert_eq!(failed.last_update, Some(edit));
    assert!(matches!(a.tick(now), Err(PeerError::Stopped)));
    assert_eq!(a.diagnostics()?, failed);
    assert!(matches!(a.take_requests(), Err(PeerError::Stopped)));
    Ok(())
}

struct Broken;

impl StateMachine for Broken {
    fn apply(&mut self, entry: Entry<'_>) -> io::Result<()> {
        if entry.data == b"Steve" {
            return Ok(());
        }

        assert_ne!(entry.data, b"panic");
        Err(io::Error::other("bad fee"))
    }
}

#[test]
fn an_error_or_panic_closes_only_the_failed_voter() -> Result<(), PeerError> {
    for command in [b"panic", b"error"] {
        let registry = Registry::new();
        let start = Instant::now();
        let mut a = Peer::create("registry", "a", registry.0.join("a"), &["a"], Broken, start)?;
        let mut b = registry.create("b", &["b"], start)?;
        let now = a.status()?.deadline;
        a.tick(now)?;
        let term = a.status()?.term;

        assert_eq!(a.progress().last_update, None);
        let first = a.propose(now, term, b"Steve")?;
        let result = catch_unwind(AssertUnwindSafe(|| a.propose(now, term, command)));
        if command == b"panic" {
            assert!(result.is_err());
        } else {
            assert!(
                matches!(result, Ok(Err(PeerError::Application(error))) if error.to_string() == "bad fee")
            );
        }
        assert!(matches!(a.state(), Err(PeerError::Stopped)));
        assert!(matches!(a.status(), Err(PeerError::Stopped)));
        assert_eq!(a.progress().group, "registry");
        assert_eq!(a.progress().last_update, Some(first));
        let failed = a.diagnostics()?;
        assert!(failed.stopped && failed.needs_drain);
        assert_eq!(failed.log.unwrap().applied, first.index + 1);
        assert_eq!(failed.last_update, Some(first));

        let mut recovered = registry.reopen("a", now)?;
        recovered.tick(recovered.status()?.deadline)?;
        assert_eq!(recovered.state()?.name, command);

        let now = b.status()?.deadline;
        b.tick(now)?;
        b.propose(now, b.status()?.term, b"Steve")?;
        assert_eq!(b.state()?.name, b"Steve");
    }
    Ok(())
}

fn round(a: &mut Peer<Sign>, b: &mut Peer<Sign>, now: Instant) -> Result<(), PeerError> {
    send_one(a, "a", b, "b", now)
}

fn send_one(
    from: &mut Peer<Sign>,
    sender: &str,
    to: &mut Peer<Sign>,
    target: &str,
    now: Instant,
) -> Result<(), PeerError> {
    let calls = from.take_requests()?;
    assert_eq!(calls.len(), 1);
    let call = &calls[0];
    assert_eq!(call.destination, target);

    let reply = to.receive(now, sender, &call.data)?;
    from.complete(now, target, call.ticket, &reply)
}

#[derive(Default)]
struct Book {
    total: u32,
    saved: HashMap<u8, u32>,
    replies: HashMap<u64, u32>,
}

impl StateMachine for Book {
    fn apply(&mut self, command: Entry<'_>) -> io::Result<()> {
        // Every request buys one $3 appointment. Replaying the same ID
        // returns the total saved by the first payment.
        let [request] = command.data else {
            return Err(io::ErrorKind::InvalidData.into());
        };
        let result = self.saved.entry(*request).or_insert_with(|| {
            self.total += 3;
            self.total
        });

        self.replies.insert(command.position.index, *result);
        Ok(())
    }
}

#[test]
fn one_deadline_from_queue_to_application() -> Result<(), PeerError> {
    let registry = Registry::new();
    let start = Instant::now();
    let mut a = Peer::create(
        "fees",
        "a",
        registry.0.join("a"),
        &["a"],
        Book::default(),
        start,
    )?;
    let now = a.status()?.deadline;
    a.tick(now)?;
    let term = a.status()?.term;
    let deadline = now + Duration::from_millis(10);

    assert!(matches!(
        a.queue_write(term, &[41], now),
        Err(PeerError::Cancelled)
    ));
    let early = a.queue_write(term, &[41], deadline)?;
    std::thread::scope(|scope| {
        scope.spawn(|| assert_eq!(early.cancel(), WriteOutcome::Cancelled));
    });
    assert!(matches!(
        a.start_write(now, &early),
        Err(PeerError::Cancelled)
    ));

    let lost = a.queue_write(term, &[41], deadline)?;
    assert_eq!(a.start_write(now, &lost)?.index, 2);
    assert_eq!(lost.cancel(), WriteOutcome::Unknown);
    assert!(matches!(
        a.check_write(now, &lost, |_, _| panic!()),
        Err(PeerError::OutcomeUnknown)
    ));

    let late = a.queue_write(term, &[42], deadline)?;
    assert_eq!(a.start_write(now, &late)?.index, 3);
    assert!(matches!(
        a.check_write(deadline, &late, |_, _| panic!()),
        Err(PeerError::OutcomeUnknown)
    ));
    assert_eq!(a.state()?.total, 6);
    drop(a);

    // Rebuild the table from the log and borrow Alice's saved result.
    let mut a = Peer::reopen("fees", "a", registry.0.join("a"), Book::default(), deadline)?;
    let now = a.status()?.deadline;
    a.tick(now)?;
    assert!(matches!(
        a.start_write(now, &early),
        Err(PeerError::Invalid)
    ));
    let retry = a.queue_write(a.status()?.term, &[41], now + Duration::from_millis(10))?;
    let position = a.start_write(now, &retry)?;
    let reply = a
        .check_write(now, &retry, |book, entry| &book.replies[&entry.index])?
        .unwrap();
    assert_eq!(reply.commit.group, "fees");
    assert_eq!(reply.commit.position, position);
    assert_eq!(position.index, 5);
    assert_eq!(*reply.result, 3);
    assert_eq!(a.state()?.total, 6);
    assert_eq!(retry.cancel(), WriteOutcome::Applied);
    Ok(())
}

#[test]
fn a_transfer_back_does_not_revive_the_first_term() -> Result<(), PeerError> {
    let registry = Registry::new();
    let start = Instant::now();
    let mut a = registry.create("a", &["a", "b"], start)?;
    let mut b = registry.create("b", &["a", "b"], start)?;
    assert!(a.status()?.known_leader.is_none());

    let now = a.status()?.deadline;
    a.tick(now)?;
    for _ in 0..3 {
        round(&mut a, &mut b, now)?;
    }

    let first = a.status()?;
    assert_eq!(first.known_leader.as_deref(), Some("a"));
    let queued = a.queue_write(first.term, b"Steve", now + Duration::from_secs(1))?;
    assert!(matches!(
        a.transfer_to(now, first.term - 1, "b"),
        Err(PeerError::NotLeader)
    ));
    assert!(matches!(
        a.transfer_to(now, first.term, "a"),
        Err(PeerError::Invalid)
    ));
    assert!(matches!(
        a.transfer_to(now, first.term, "b\0c"),
        Err(PeerError::Invalid)
    ));

    // The handoff goes to B. Its vote request and opening entry go to A.
    a.transfer_to(now, first.term, "b")?;
    assert!(a.status()?.transferring);
    assert!(matches!(
        a.propose(now, first.term, b"Steve"),
        Err(PeerError::Busy)
    ));
    round(&mut a, &mut b, now)?;
    send_one(&mut b, "b", &mut a, "a", now)?;
    send_one(&mut b, "b", &mut a, "a", now)?;

    let second = a.status()?;
    assert_eq!(second.known_leader.as_deref(), Some("b"));
    assert!(!second.transferring && second.term > first.term);
    b.transfer_to(now, second.term, "a")?;
    send_one(&mut b, "b", &mut a, "a", now)?;
    round(&mut a, &mut b, now)?;
    round(&mut a, &mut b, now)?;

    let current = a.status()?;
    assert!(current.leader_ready && current.term > second.term);
    assert!(matches!(
        a.start_write(now, &queued),
        Err(PeerError::NotLeader)
    ));
    assert_eq!(queued.cancel(), WriteOutcome::Cancelled);
    assert!(matches!(
        a.propose(now, first.term, b"Steve"),
        Err(PeerError::NotLeader)
    ));
    assert_eq!(a.propose(now, current.term, b"Steve")?.index, 4);
    Ok(())
}

#[test]
fn covered_retry_does_not_activate_twice() -> Result<(), PeerError> {
    use quorumkit::raft::{InstallPublication, InstallStep, OfferOutcome, SuffixDecision};

    let registry = Registry::new();
    let start = Instant::now();
    let mut a = registry.create("a", &["a"], start)?;
    let mut b = Peer::join_as_learner(
        "registry",
        "b",
        registry.0.join("b"),
        Sign::default(),
        start,
    )?;
    let mut now = a.status()?.deadline;
    a.tick(now)?;
    let term = a.status()?.term;
    let cut = a.propose(now, term, b"Steve")?;
    a.snapshot(now)?;
    let read = a.read_membership(now, term)?;
    let current = a.check_membership(read)?.unwrap();
    let _change = a.add_voter(now, "b", &current)?;
    round(&mut a, &mut b, now)?;

    now += Duration::from_millis(100);
    a.tick(now)?;
    let calls = a.take_requests()?;
    assert_eq!(calls.len(), 1);
    let offer = &calls[0];
    let sent = a.snapshot_transfers()?;
    assert_eq!(
        (sent.encoded, sent.outstanding, sent.latest),
        (1, 1, Some(cut))
    );
    assert_eq!(sent.request_bytes, offer.data.len() as u64);
    assert_eq!(sent.peak_request_bytes, sent.request_bytes);
    assert!(!sent.saturated && sent.paced == 0);

    // Lose the first reply. The same request still names the original cut.
    let _lost = b.receive(now, "a", &offer.data)?;
    let first = b.installations()?;
    assert_eq!(first.outcome, OfferOutcome::Ready);
    assert_eq!(first.publication, InstallPublication::Published);
    assert_eq!(first.suffix, SuffixDecision::Discard);
    assert_eq!(first.through, InstallStep::LoadReturned);
    assert_eq!(first.first_index, Some(1));
    assert_eq!(first.latest, Some(cut));
    assert_eq!(first.cut, Some(cut));
    assert_eq!((first.offers, first.activated, first.reopened), (1, 1, 0));

    let reply = b.receive(now, "a", &offer.data)?;
    a.complete(now, "b", offer.ticket, &reply)?;
    let retry = b.installations()?;
    assert_eq!(retry.outcome, OfferOutcome::Covered);
    assert_eq!((retry.offers, retry.covered, retry.validated), (2, 1, 1));
    assert_eq!((retry.published, retry.ready, retry.activated), (1, 1, 1));
    assert_eq!(retry.image_bytes, 2 * first.image_bytes);
    // The host delivered one packet twice. The sender encoded it once.
    let finished = a.snapshot_transfers()?;
    assert_eq!(
        (finished.replies, finished.no_reply, finished.outstanding),
        (1, 0, 0)
    );
    assert_eq!((finished.retries, finished.retry_bytes), (0, 0));
    assert_eq!(sent.outstanding, 1);
    drop(b);

    let back = registry.reopen("b", now)?;
    let loaded = back.installations()?;
    assert_eq!(
        (loaded.offers, loaded.activated, loaded.reopened),
        (0, 0, 1)
    );
    assert_eq!(loaded.cut, None);
    Ok(())
}

#[test]
fn a_learner_needs_both_voter_entries() -> Result<(), PeerError> {
    let registry = Registry::new();
    let mut now = Instant::now();
    let mut a = registry.create("a", &["a"], now)?;
    let mut b = Peer::join_as_learner("registry", "b", registry.0.join("b"), Sign::default(), now)?;

    now = a.status()?.deadline;
    a.tick(now)?;
    let term = a.status()?.term;

    let read = a.read_membership(now, term)?;
    assert!(matches!(b.check_membership(read), Err(PeerError::Invalid)));
    let first = a.check_membership(read)?.unwrap();
    assert_eq!(first.voters, ["a"]);
    assert_eq!((first.applied, first.configuration_index), (1, 0));

    assert!(matches!(
        a.remove_voter(now, "a", &first),
        Err(PeerError::Invalid)
    ));
    assert!(matches!(
        a.add_voter(now, "b\0c", &first),
        Err(PeerError::Invalid)
    ));

    let mut wrong = first.clone();
    wrong.group = "other".into();
    assert!(matches!(
        a.add_voter(now, "b", &wrong),
        Err(PeerError::StaleMembership)
    ));

    let add = a.add_voter(now, "b", &first)?;
    assert!(matches!(
        a.add_voter(now, "c", &first),
        Err(PeerError::Busy)
    ));
    assert!(matches!(a.begin_read(now, term), Err(PeerError::Busy)));
    assert!(matches!(b.check_change(add), Err(PeerError::Invalid)));
    assert_eq!(a.check_membership(read)?.as_ref(), Some(&first));

    let catchup = a.read_membership(now, term)?;
    assert!(matches!(
        a.check_membership(read),
        Err(PeerError::StaleMembership)
    ));

    let waiting = a.check_membership(catchup)?.unwrap();
    assert!(!waiting.is_stable());
    assert_eq!(waiting.voters, ["a"]);
    assert_eq!(waiting.target.unwrap(), ["a", "b"]);
    round(&mut a, &mut b, now)?;

    now += Duration::from_millis(100);
    a.tick(now)?;
    round(&mut a, &mut b, now)?;

    let read = a.read_membership(now, term)?;
    assert_eq!(a.check_membership(read)?, None);
    round(&mut a, &mut b, now)?;

    let joint = a.check_membership(read)?.unwrap();
    assert!(!joint.is_stable());
    assert_eq!(joint.voters, ["a", "b"]);
    assert_eq!(joint.old_voters, ["a"]);
    assert_eq!(joint.target.as_ref(), Some(&joint.voters));
    assert_eq!(a.check_change(add)?, None);
    assert!(matches!(
        a.remove_voter(now, "b", &joint),
        Err(PeerError::StaleMembership)
    ));

    let read = a.read_membership(now, term)?;
    round(&mut a, &mut b, now)?;
    let pair = a.check_membership(read)?.unwrap();
    assert!(pair.is_stable());
    assert_eq!(pair.voters, joint.voters);
    assert_eq!(pair.configuration_index, 4);
    assert_eq!(pair.applied, 5);

    // B confirmed the voter list before Bob asked. Wait for its next reply.
    let query = a.begin_read(now, term)?;
    assert!(a.check_read(query)?.is_none());
    assert!(matches!(b.check_read(query), Err(PeerError::Invalid)));
    round(&mut a, &mut b, now)?;
    assert!(a.check_read(query)?.unwrap().edits.is_empty());
    assert_eq!(a.status()?.applied, pair.applied);
    assert!(matches!(a.check_read(query), Err(PeerError::Invalid)));

    a.snapshot(now)?;
    let added = a.check_change(add)?.unwrap();
    assert_eq!(added.group, "registry");
    assert_eq!(added.position, LogPosition { term, index: 4 });
    assert!(a.read_at_least(&added)?.is_some());
    assert!(b.read_at_least(&added)?.is_some());
    assert!(matches!(
        a.remove_voter(now, "b", &pair),
        Err(PeerError::StaleMembership)
    ));

    let read = a.read_membership(now, term)?;
    round(&mut a, &mut b, now)?;
    let mut current = a.check_membership(read)?.unwrap();
    current.voters.reverse();

    let remove = a.remove_voter(now, "b", &current)?;
    assert_eq!(a.check_change(remove)?, None);
    round(&mut a, &mut b, now)?;
    let removed = a.check_change(remove)?.unwrap();
    assert_eq!(removed.position, LogPosition { term, index: 7 });
    assert!(matches!(
        a.add_voter(now, "b", &first),
        Err(PeerError::StaleMembership)
    ));

    let edit = a.propose(now, term, b"Steve")?;
    let query = a.begin_read(now, term)?;
    let state = a.check_read(query)?.unwrap();
    assert_eq!(state.edits, [edit]);
    assert_eq!(state.name, b"Steve");

    // B still owns its store. Only a stable read after removal can
    // authorize retirement once the process has let go of its lock.
    let disk = registry.0.join("b");
    let latest = a.read_membership(now, term)?;
    let single = a.check_membership(latest)?.unwrap();
    assert!(matches!(single.retire("b", &disk), Err(PeerError::Retire)));
    drop(b);

    for stale in [&first, &joint, &pair] {
        assert!(matches!(
            stale.retire("b", &disk),
            Err(PeerError::StaleMembership)
        ));
    }
    single.retire("b", &disk)?;
    single.retire("b", &disk)?;
    assert!(matches!(registry.reopen("b", now), Err(PeerError::Open)));
    drop(a);

    let mut a = registry.reopen("a", now)?;
    assert!(matches!(a.check_change(remove), Err(PeerError::Invalid)));
    assert!(matches!(a.check_membership(read), Err(PeerError::Invalid)));
    a.tick(a.status()?.deadline)?;
    assert!(a.status()?.leader_ready);
    assert_eq!(a.state()?.edits, [edit]);
    assert_eq!(first.voters, ["a"]);
    Ok(())
}

#[test]
fn only_the_second_attempt_can_get_the_final_position() -> Result<(), PeerError> {
    let registry = Registry::new();
    let mut now = Instant::now();
    let mut a = registry.create("a", &["a"], now)?;
    let b = Peer::join_as_learner("registry", "b", registry.0.join("b"), Sign::default(), now)?;
    drop(b);
    let mut b = registry.reopen("b", now)?;

    now = a.status()?.deadline;
    a.tick(now)?;
    let term = a.status()?.term;

    let read = a.read_membership(now, term)?;
    let start = a.check_membership(read)?.unwrap();
    let first = a.add_voter(now, "b", &start)?;
    let lost = a.take_requests()?.pop().unwrap();

    now += Duration::from_secs(10);
    let second = a.add_voter(now, "b", &start)?;
    assert!(matches!(
        a.check_change(first),
        Err(PeerError::OutcomeUnknown)
    ));
    round(&mut a, &mut b, now)?;
    a.complete(now, "b", lost.ticket, &[])?;

    for _ in 0..3 {
        assert_eq!(a.check_change(second)?, None);
        now += Duration::from_millis(100);
        a.tick(now)?;
        round(&mut a, &mut b, now)?;
    }

    assert!(matches!(
        a.check_change(first),
        Err(PeerError::OutcomeUnknown)
    ));
    assert_eq!(a.check_change(second)?.unwrap().position.index, 3);

    let read = a.read_membership(now, term)?;
    round(&mut a, &mut b, now)?;
    let pair = a.check_membership(read)?.unwrap();
    let remove = a.remove_voter(now, "a", &pair)?;
    let pending = a.read_membership(now, term)?;
    assert_eq!(a.check_membership(pending)?, None);

    a.tick(now + Duration::from_millis(100))?;
    a.tick(now + Duration::from_secs(3))?;
    assert!(!a.status()?.leader_ready);
    assert!(matches!(
        a.check_membership(pending),
        Err(PeerError::StaleMembership)
    ));
    assert!(matches!(
        a.check_change(remove),
        Err(PeerError::OutcomeUnknown)
    ));
    Ok(())
}

fn to_b(a: &mut Peer<Sign>, now: Instant) -> Result<Request, PeerError> {
    let mut calls = a.take_requests()?.into_iter();
    let b = calls.next().unwrap();
    let c = calls.next().unwrap();
    assert!(calls.next().is_none());
    assert_eq!(b.destination, "b");
    assert_eq!(c.destination, "c");
    assert_ne!(b.ticket.number(), c.ticket.number());

    a.complete(now, "c", c.ticket, &[])?;
    Ok(b)
}

fn exchange(a: &mut Peer<Sign>, b: &mut Peer<Sign>, now: Instant) -> Result<(), PeerError> {
    let call = to_b(a, now)?;
    assert!(matches!(
        b.receive(now, "c", &call.data),
        Err(PeerError::Invalid)
    ));
    let reply = b.receive(now, "a", &call.data)?;
    assert!(matches!(
        a.complete(now, "c", call.ticket, &reply),
        Err(PeerError::Invalid)
    ));

    a.complete(now, "b", call.ticket, &reply)?;
    a.complete(now, "b", call.ticket, &reply)
}

#[test]
fn stale_reply_and_follower_restart() -> Result<(), PeerError> {
    let registry = Registry::new();
    let voters = ["a", "b", "c"];
    let start = Instant::now();
    let mut a = registry.create("a", &voters, start)?;
    let mut b = registry.create("b", &voters, start)?;
    assert!(matches!(
        b.receive(start, "a", &[]),
        Err(PeerError::Invalid)
    ));

    let now = a.status()?.deadline;
    a.tick(now)?;
    let old = to_b(&mut a, now)?;
    drop(a);
    let late = b.receive(now, "a", &old.data)?;

    let mut a = registry.reopen("a", now)?;
    let now = a.status()?.deadline;
    a.tick(now)?;
    let current = to_b(&mut a, now)?;
    assert_eq!(current.ticket.number(), old.ticket.number());
    assert_ne!(current.ticket, old.ticket);
    assert!(matches!(
        a.complete(now, "b", old.ticket, &late),
        Err(PeerError::Invalid)
    ));

    let reply = b.receive(now, "a", &current.data)?;
    a.complete(now, "b", current.ticket, &reply)?;
    exchange(&mut a, &mut b, now)?;
    exchange(&mut a, &mut b, now)?;
    assert!(a.status()?.leader_ready);

    let edit = a.propose(now, a.status()?.term, b"Steve")?;
    assert!(a.state()?.edits.is_empty());
    exchange(&mut a, &mut b, now)?;
    assert_eq!(a.state()?.edits, [edit]);
    assert!(b.state()?.edits.is_empty());

    let commit = CommitPosition {
        group: "registry".into(),
        position: a.state()?.edits[0],
    };
    let other = CommitPosition {
        group: "fees".into(),
        position: edit,
    };
    assert!(matches!(a.read_at_least(&other), Err(PeerError::Invalid)));
    assert!(b.read_at_least(&commit)?.is_none());
    drop(b);

    let mut b = registry.reopen("b", now)?;
    assert!(b.read_at_least(&commit)?.is_none());
    let now = a.status()?.deadline;
    a.tick(now)?;
    exchange(&mut a, &mut b, now)?;
    let state = b.read_at_least(&commit)?.unwrap();
    assert_eq!(state.edits, [edit]);
    assert_eq!(state.name, b"Steve");
    Ok(())
}
