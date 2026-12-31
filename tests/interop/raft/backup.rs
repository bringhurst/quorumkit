//! A retry must find the original payment even when the next fee has changed the total.
use quorumkit::raft::{Backup, BackupOptions, Entry, Peer, StateMachine};
use std::error::Error;
use std::io::{self, Read};
use std::path::Path;
use std::time::Instant;

#[derive(Default)]
struct Book(Vec<[u8; 3]>);

impl Book {
    fn charge(&mut self, id: u8, fee: u8) -> i32 {
        if let Some([_, amount, saved]) = self.0.iter().find(|row| row[0] == id) {
            return if *amount == fee {
                i32::from(*saved)
            } else {
                -1
            };
        }
        let next = self.0.last().map_or(0, |row| row[2]) + fee;
        self.0.push([id, fee, next]);
        i32::from(next)
    }

    fn decode(bytes: &[u8]) -> Self {
        assert_eq!(bytes.len(), 1 + 3 * usize::from(bytes[0]));
        let mut book = Self::default();
        for row in bytes[1..].chunks_exact(3) {
            assert_eq!(book.charge(row[0], row[1]), i32::from(row[2]));
        }
        assert_eq!(book.0.len(), usize::from(bytes[0]));
        book
    }
}

impl StateMachine for Book {
    const SNAPSHOT_FORMAT: Option<&'static str> = Some("receipts/1");

    fn apply(&mut self, entry: Entry<'_>) -> io::Result<()> {
        assert_eq!(entry.data.len(), 2);
        self.charge(entry.data[0], entry.data[1]);
        Ok(())
    }

    fn snapshot(&self) -> io::Result<Vec<u8>> {
        let mut bytes = vec![u8::try_from(self.0.len()).unwrap()];
        bytes.extend_from_slice(self.0.as_flattened());
        Ok(bytes)
    }

    fn prepare_restore(&self, image: Entry<'_>) -> io::Result<Self> {
        Ok(Self::decode(image.data))
    }
}

fn main() -> Result<(), Box<dyn Error>> {
    let args: Vec<_> = std::env::args().collect();
    if args[1] == "read" {
        let mut bytes = Vec::new();
        io::stdin().take(8).read_to_end(&mut bytes)?;
        let mut book = Book::decode(&bytes);
        println!(
            "{} {} {}",
            book.charge(41, 7),
            book.charge(41, 1),
            book.charge(43, 1)
        );
        return Ok(());
    }

    assert_eq!(args[1], "write");
    let root = Path::new(&args[2]);
    let mut job = Backup::reserve(BackupOptions {
        spool: &root.join("queue"),
        instance: "registry-2026",
        job: "morning",
        group: "fees",
        snapshot_format: "receipts/1",
        minimum_index: 3,
        queue_bytes: 256 << 20,
        reserve_bytes: 64 << 20,
    })?;
    let mut voter = Peer::create(
        "fees",
        "a",
        root.join("voter"),
        &["a"],
        Book::default(),
        Instant::now(),
    )?;
    let now = voter.status()?.deadline;
    voter.tick(now)?;
    let term = voter.status()?.term;
    voter.propose(now, term, &[41, 7])?;
    let second = voter.propose(now, term, &[42, 2])?;
    voter.snapshot(now)?;
    assert_eq!(job.pin(&mut voter)?, Some(second));
    drop(voter);
    job.finish()?;
    Ok(())
}
