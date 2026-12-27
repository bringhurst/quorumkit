//! A asks B to save a sale. Pull the plug before B learns the commit.
//! Will the cashier apply the order on restart? See Raft, section 5.3.

#![cfg(feature = "raft-peer")]

use quorumkit::raft::{Entry, LogPosition, Peer, PeerError, Request, StateMachine};
use std::os::unix::fs::DirBuilderExt;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::path::PathBuf;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::{Duration, Instant};
use std::{env, fs, io};

struct Shop(PathBuf);

impl Shop {
    fn new() -> Self {
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let id = NEXT.fetch_add(1, Ordering::Relaxed);
        let root = env::temp_dir().join(format!("raft shop {}-{id}", std::process::id()));
        fs::DirBuilder::new().mode(0o700).create(&root).unwrap();
        Self(root)
    }

    fn create(&self, local: &str, voters: &[&str], now: Instant) -> Result<Peer<Sign>, PeerError> {
        Peer::create(
            "moon",
            local,
            self.0.join(local),
            voters,
            Sign::default(),
            now,
        )
    }

    fn reopen(&self, local: &str, now: Instant) -> Result<Peer<Sign>, PeerError> {
        Peer::reopen("moon", local, self.0.join(local), Sign::default(), now)
    }
}

impl Drop for Shop {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}

#[derive(Default)]
struct Sign {
    name: Vec<u8>,
    sales: Vec<LogPosition>,
    restored: Option<LogPosition>,
}

impl StateMachine for Sign {
    fn apply(&mut self, order: Entry<'_>) -> io::Result<()> {
        self.sales.push(order.position);
        self.name = order.data.to_vec();
        Ok(())
    }

    fn snapshot(&self) -> io::Result<Vec<u8>> {
        Ok(self.name.clone())
    }

    fn restore(&mut self, image: Entry<'_>) -> io::Result<()> {
        self.restored = Some(image.position);
        self.name = image.data.to_vec();
        Ok(())
    }
}

#[test]
fn reject_invalid_arguments_before_creating_the_directory() -> Result<(), PeerError> {
    let shop = Shop::new();
    let now = Instant::now();
    let long = "🌕".repeat(65);

    for roster in [
        &[][..],
        &["a", "a"],
        &["b"],
        &["a", "b\0c"],
        &["a", &long],
        &["a"; 513],
    ] {
        assert!(matches!(
            shop.create("a", roster, now),
            Err(PeerError::Invalid)
        ));
    }

    let bad_path = Peer::create("moon", "a", "bad\0path", &["a"], Sign::default(), now);
    assert!(matches!(bad_path, Err(PeerError::Invalid)));
    assert_eq!(fs::read_dir(&shop.0).unwrap().count(), 0);

    let mut a = shop.create("a", &["a"], now)?;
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
    let shop = Shop::new();
    let mut a = shop.create("a", &["a"], Instant::now())?;
    assert!(matches!(a.step(Duration::ZERO), Err(PeerError::Invalid)));
    assert!(matches!(a.step(Duration::MAX), Err(PeerError::Invalid)));

    for timeout in [
        Duration::ZERO,
        Duration::from_nanos(1),
        Duration::from_secs(61),
    ] {
        assert!(matches!(
            a.connect(&shop.0, timeout),
            Err(PeerError::Invalid)
        ));
    }

    let timeout = Duration::from_millis(500);
    assert!(matches!(
        a.connect("a\0b", timeout),
        Err(PeerError::Invalid)
    ));
    assert!(matches!(
        a.connect(shop.0.join("missing"), timeout),
        Err(PeerError::Configuration | PeerError::TransportUnavailable)
    ));

    a.tick(a.status()?.deadline)?;
    assert!(matches!(
        a.connect(&shop.0, timeout),
        Err(PeerError::Invalid)
    ));
    assert!(a.status()?.leader_ready);
    Ok(())
}

#[test]
fn snapshot_and_directory_ownership() -> Result<(), PeerError> {
    let shop = Shop::new();
    let start = Instant::now();
    let mut a = shop.create("a", &["a"], start)?;
    assert!(matches!(shop.reopen("a", start), Err(PeerError::Open)));

    let now = a.status()?.deadline;
    a.tick(now)?;
    let term = a.status()?.term;
    assert!(matches!(
        a.propose(now, term - 1, b""),
        Err(PeerError::NotLeader)
    ));

    let empty = a.propose(now, term, b"")?;
    let sale = a.propose(now, term, b"S\0\xff")?;
    assert_eq!(a.state()?.sales, [empty, sale]);
    assert_eq!(a.status()?.committed, sale.index);
    a.snapshot(now)?;
    drop(a);

    assert!(matches!(
        shop.create("a", &["a"], now),
        Err(PeerError::Open)
    ));

    let wrong = Peer::reopen("moon", "b", shop.0.join("a"), Sign::default(), now);
    assert!(matches!(wrong, Err(PeerError::Open)));

    let missing = Peer::reopen("moon", "a", shop.0.join("a"), Broken, now);
    assert!(matches!(missing, Err(PeerError::Application(_))));

    let reopened = shop.reopen("a", now)?;
    assert_eq!(reopened.state()?.restored, Some(sale));
    assert!(reopened.state()?.sales.is_empty());
    assert_eq!(reopened.state()?.name, b"S\0\xff");
    assert_eq!(reopened.status()?.applied, sale.index);
    drop(reopened);

    fs::write(shop.0.join("a/quorumkit/identity.v1"), b"bad").unwrap();
    assert!(matches!(shop.reopen("a", now), Err(PeerError::Open)));
    assert!(matches!(
        shop.create("a", &["a"], now),
        Err(PeerError::Open)
    ));
    Ok(())
}

#[test]
fn failed_snapshot_publication_stops_the_voter() -> Result<(), PeerError> {
    let shop = Shop::new();
    let mut a = shop.create("a", &["a"], Instant::now())?;
    let now = a.status()?.deadline;
    a.tick(now)?;
    a.propose(now, a.status()?.term, b"Steve")?;

    fs::create_dir(shop.0.join("a/quorumkit/image")).unwrap();
    assert!(matches!(a.snapshot(now), Err(PeerError::Stopped)));
    assert!(matches!(a.tick(now), Err(PeerError::Stopped)));
    assert!(matches!(a.take_requests(), Err(PeerError::Stopped)));
    Ok(())
}

struct Broken;

impl StateMachine for Broken {
    fn apply(&mut self, order: Entry<'_>) -> io::Result<()> {
        assert_ne!(order.data, b"panic");
        Err(io::Error::other("bad price"))
    }
}

#[test]
fn an_error_or_panic_closes_only_the_failed_voter() -> Result<(), PeerError> {
    for command in [b"panic", b"error"] {
        let shop = Shop::new();
        let start = Instant::now();
        let mut a = Peer::create("moon", "a", shop.0.join("a"), &["a"], Broken, start)?;
        let mut b = shop.create("b", &["b"], start)?;
        let now = a.status()?.deadline;
        a.tick(now)?;
        let term = a.status()?.term;

        let result = catch_unwind(AssertUnwindSafe(|| a.propose(now, term, command)));
        if command == b"panic" {
            assert!(result.is_err());
        } else {
            assert!(
                matches!(result, Ok(Err(PeerError::Application(error))) if error.to_string() == "bad price")
            );
        }
        assert!(matches!(a.state(), Err(PeerError::Stopped)));
        assert!(matches!(a.status(), Err(PeerError::Stopped)));

        let mut recovered = shop.reopen("a", now)?;
        recovered.tick(recovered.status()?.deadline)?;
        assert_eq!(recovered.state()?.name, command);

        let now = b.status()?.deadline;
        b.tick(now)?;
        b.propose(now, b.status()?.term, b"Steve")?;
        assert_eq!(b.state()?.name, b"Steve");
    }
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
    let shop = Shop::new();
    let voters = ["a", "b", "c"];
    let start = Instant::now();
    let mut a = shop.create("a", &voters, start)?;
    let mut b = shop.create("b", &voters, start)?;
    assert!(matches!(
        b.receive(start, "a", &[]),
        Err(PeerError::Invalid)
    ));

    let now = a.status()?.deadline;
    a.tick(now)?;
    let old = to_b(&mut a, now)?;
    drop(a);
    let late = b.receive(now, "a", &old.data)?;

    let mut a = shop.reopen("a", now)?;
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

    let sale = a.propose(now, a.status()?.term, b"Steve")?;
    assert!(a.state()?.sales.is_empty());
    exchange(&mut a, &mut b, now)?;
    assert_eq!(a.state()?.sales, [sale]);
    assert!(b.state()?.sales.is_empty());
    drop(b);

    let mut b = shop.reopen("b", now)?;
    let now = a.status()?.deadline;
    a.tick(now)?;
    exchange(&mut a, &mut b, now)?;
    assert_eq!(b.state()?.sales, [sale]);
    assert_eq!(b.state()?.name, b"Steve");
    Ok(())
}
