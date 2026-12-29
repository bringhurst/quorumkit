//! What if A's store panics after writing Steve? Try the same power cuts
//! as tests/c/abd/peer.c. Then catch a panic and ask for another write.

use quorumkit::abd::{
    Completion, Error, Image, MemoryStore, Options, Phase, ReadResult, RegisterError, Request,
    Step, Store, Tag, WriteReceipt, Writers,
};
use std::io;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::sync::Arc;

const BOARDS: Options<'_> = Options {
    name: b"sign",
    peers: 3,
    writers: Writers::One(0),
    initial: b"Gale",
    encoding: b"bytes",
};
const ONE: Options<'_> = Options { peers: 1, ..BOARDS };

fn to(step: &Step, peer: u64) -> &[u8] {
    &step.outgoing.iter().find(|p| p.to == peer).unwrap().data
}

#[test]
fn frozen_read_and_retry() -> Result<(), RegisterError> {
    let mut first = MemoryStore::default();
    let mut second = MemoryStore::default();
    let mut a = BOARDS.create(0, &mut first)?;
    let mut b = BOARDS.create(1, &mut second)?;
    assert!(matches!(
        b.begin_write(b"Glen"),
        Err(RegisterError::Peer(Error::NotWriter))
    ));

    let update = a.begin_write(b"Steve\0")?;
    let query = b.begin_read()?;
    assert_eq!(b.status()?.phase, Phase::Query);
    assert!(matches!(
        b.begin_read(),
        Err(RegisterError::Peer(Error::Busy))
    ));
    assert_eq!(b.retry()?.outgoing, query.outgoing);

    let report = a.receive(1, to(&query, 0))?;
    assert_eq!(a.status()?.pending, update.started);
    assert!(b.receive(2, to(&report, 1))?.outgoing.is_empty());
    assert!(b.receive(0, b"x")?.outgoing.is_empty());
    let copy = b.receive(0, to(&report, 1))?;
    assert_eq!(b.status()?.phase, Phase::Copy);

    let ack = b.receive(0, to(&update, 1))?;
    let receipt = a.receive(1, to(&ack, 0))?;
    let tag = Tag {
        counter: 1,
        writer: 0,
    };
    assert_eq!(
        receipt.completed,
        Some(Completion::Written(WriteReceipt {
            request: update.started.unwrap(),
            tag
        }))
    );

    let later = a.begin_write(b"Shirley")?;
    b.receive(0, to(&later, 1))?;
    assert_eq!(b.status()?.local.counter, 2);
    assert_eq!(b.retry()?.outgoing, copy.outgoing);

    let saved = a.receive(1, to(&copy, 0))?;
    let answer = b.receive(0, to(&saved, 1))?;
    assert_eq!(
        answer.completed,
        Some(Completion::Read(ReadResult {
            request: query.started.unwrap(),
            tag,
            value: b"Steve\0".to_vec(),
        }))
    );
    assert!(b.receive(0, to(&saved, 1))?.completed.is_none());
    assert_eq!(b.status()?.phase, Phase::Idle);
    Ok(())
}

#[test]
fn two_writers_lose_a_reply() -> Result<(), RegisterError> {
    let boards = Options {
        peers: 2,
        writers: Writers::All,
        ..BOARDS
    };
    let mut first = MemoryStore::default();
    let mut second = MemoryStore::default();
    let late = {
        let mut a = boards.create(0, &mut first)?;
        let mut b = boards.create(1, &mut second)?;
        let left = a.begin_write(b"Steve")?;
        let right = b.begin_write(b"Shirley")?;

        let report_a = a.receive(1, to(&right, 0))?;
        let report_b = b.receive(0, to(&left, 1))?;
        let update_a = a.receive(1, to(&report_b, 0))?;
        let update_b = b.receive(0, to(&report_a, 1))?;
        assert_eq!(
            a.status()?.local,
            Tag {
                counter: 1,
                writer: 0
            }
        );
        assert_eq!(
            b.status()?.local,
            Tag {
                counter: 1,
                writer: 1
            }
        );

        let late = b.receive(0, to(&update_a, 1))?;
        let ack = a.receive(1, to(&update_b, 0))?;
        assert!(b.receive(0, to(&ack, 1))?.completed.is_some());
        late
    };

    let mut a = boards.reopen(0, &mut first)?;
    let mut b = boards.reopen(1, &mut second)?;
    let query = a.begin_write(b"\0\xff")?;
    let report = b.receive(0, to(&query, 1))?;
    let update = a.receive(1, to(&report, 0))?;
    assert!(a.receive(1, to(&late, 0))?.completed.is_none());
    let request = Request {
        owner: 0,
        sequence: 2,
    };
    assert_eq!(a.status()?.pending, Some(request));

    let ack = b.receive(0, to(&update, 1))?;
    let step = a.receive(1, to(&ack, 0))?;
    assert_eq!(
        step.completed,
        Some(Completion::Written(WriteReceipt {
            request,
            tag: Tag {
                counter: 2,
                writer: 0
            },
        }))
    );
    Ok(())
}

#[test]
fn detect_a_lost_reservation_on_the_next_read() -> Result<(), RegisterError> {
    let mut first = MemoryStore::default();
    let mut second = MemoryStore::default();
    let mut b = BOARDS.create(1, &mut second)?;
    let update = BOARDS.create(0, &mut first)?.begin_write(b"Steve")?;
    b.receive(0, to(&update, 1))?;

    // Give A an empty disk on purpose. B knows a counter A has forgotten.
    let mut empty = MemoryStore::default();
    let mut a = BOARDS.create(0, &mut empty)?;
    let query = a.begin_read()?;
    let report = b.receive(0, to(&query, 1))?;
    assert!(matches!(
        a.receive(1, to(&report, 0)),
        Err(RegisterError::Peer(Error::LostReservation))
    ));
    assert_eq!(a.status(), Err(Error::Stopped));
    Ok(())
}

#[test]
fn conflicting_bytes_leave_the_last_good_save_alone() -> Result<(), RegisterError> {
    let mut first = MemoryStore::default();
    let mut second = MemoryStore::default();
    let update = BOARDS.create(0, &mut first)?.begin_write(b"Steve")?;
    let mut packet = to(&update, 1).to_vec();
    BOARDS.create(1, &mut second)?.receive(0, &packet)?;
    let saved = second.load()?;

    *packet.last_mut().unwrap() = b'x';
    let mut b = BOARDS.reopen(1, &mut second)?;
    assert!(matches!(
        b.receive(0, &packet),
        Err(RegisterError::Peer(Error::Conflict))
    ));
    assert_eq!(b.status(), Err(Error::Stopped));
    drop(b);
    assert_eq!(second.load()?, saved);
    Ok(())
}

enum Cut {
    Before,
    After,
    Panic,
}

struct Disk {
    store: MemoryStore,
    cut: Option<Cut>,
}

impl Store for Disk {
    fn load(&mut self) -> io::Result<Option<Image>> {
        self.store.load()
    }

    fn save(&mut self, image: Image) -> io::Result<()> {
        if image.generation == 1 {
            return self.store.save(image);
        }

        let cut = self.cut.take();
        if !matches!(cut, Some(Cut::Before)) {
            self.store.save(image)?;
        }

        match cut {
            Some(Cut::Panic) => panic!("lost contact after the save"),
            Some(_) => Err(io::Error::other("power cut")),
            None => Ok(()),
        }
    }
}

#[test]
fn uncertain_saves_stop_the_handle() -> Result<(), RegisterError> {
    for cut in [Cut::Before, Cut::After, Cut::Panic] {
        let published = !matches!(cut, Cut::Before);
        let panics = matches!(cut, Cut::Panic);
        let mut disk = Disk {
            store: MemoryStore::default(),
            cut: Some(cut),
        };
        let mut peer = ONE.create(0, &mut disk)?;
        if panics {
            let result = catch_unwind(AssertUnwindSafe(|| peer.begin_write(b"Steve")));
            assert!(result.is_err());
        } else {
            assert!(matches!(
                peer.begin_write(b"Steve"),
                Err(RegisterError::Store(_))
            ));
        }
        assert_eq!(peer.status(), Err(Error::Stopped));
        assert!(matches!(
            peer.retry(),
            Err(RegisterError::Peer(Error::Stopped))
        ));
        drop(peer);

        let mut peer = ONE.reopen(0, &mut disk)?;
        let read = peer.begin_read()?;
        let request = Request {
            owner: 0,
            sequence: if published { 2 } else { 1 },
        };
        assert_eq!(read.started, Some(request));
        assert_eq!(
            read.completed,
            Some(Completion::Read(ReadResult {
                request,
                tag: Tag {
                    counter: u64::from(published),
                    writer: 0
                },
                value: if published {
                    b"Steve".to_vec()
                } else {
                    b"Gale".to_vec()
                },
            }))
        );
    }
    Ok(())
}

#[test]
fn lost_read_spends_a_number() -> Result<(), RegisterError> {
    let mut disk = Disk {
        store: MemoryStore::default(),
        cut: Some(Cut::After),
    };
    assert!(matches!(
        ONE.create(0, &mut disk)?.begin_read(),
        Err(RegisterError::Store(_))
    ));
    let mut peer = ONE.reopen(0, &mut disk)?;
    assert_eq!(peer.begin_read()?.started.unwrap().sequence, 2);
    Ok(())
}

#[test]
fn last_peer_and_maximum_value() -> Result<(), RegisterError> {
    let mut disk = MemoryStore::default();
    let boards = Options {
        peers: 64,
        ..BOARDS
    };
    let query = boards.create(0, &mut disk)?.begin_read()?;
    let packets = query.outgoing;
    assert_eq!(packets.len(), 63);
    assert_eq!(packets[62].to, 63);
    assert!(Arc::ptr_eq(&packets[0].data, &packets[62].data));

    let mut disk = MemoryStore::default();
    let value = vec![0xff; 65536];
    let boards = Options {
        name: &[1; 255],
        encoding: &[2; 255],
        writers: Writers::All,
        initial: &value,
        ..ONE
    };
    let mut a = boards.create(0, &mut disk)?;
    assert!(matches!(
        a.begin_write(&vec![0; 65537]),
        Err(RegisterError::Peer(Error::ValueTooLarge))
    ));
    for bytes in [b"".as_slice(), &value] {
        a.begin_write(bytes)?;
        let read = a.begin_read()?;
        assert!(
            matches!(read.completed, Some(Completion::Read(ReadResult { value, .. })) if value == bytes)
        );
    }
    drop(a);

    let mut b = boards.reopen(0, &mut disk)?;
    assert_eq!(b.begin_read()?.started.unwrap().sequence, 5);
    Ok(())
}

#[test]
fn reject_missing_wrong_and_damaged_disk() -> Result<(), RegisterError> {
    let mut disk = MemoryStore::default();
    assert!(matches!(
        BOARDS.reopen(0, &mut disk),
        Err(RegisterError::Store(_))
    ));
    let bad = Options {
        writers: Writers::One(u64::MAX),
        ..BOARDS
    };
    assert!(matches!(
        bad.create(0, &mut disk),
        Err(RegisterError::Peer(Error::Invalid))
    ));
    assert!(disk.load()?.is_none());

    BOARDS.create(0, &mut disk)?.begin_write(b"Steve")?;
    assert!(matches!(
        BOARDS.create(0, &mut disk),
        Err(RegisterError::Store(_))
    ));
    assert!(matches!(
        BOARDS.reopen(1, &mut disk),
        Err(RegisterError::Peer(Error::BadImage))
    ));

    let mut saved = disk.load()?.unwrap();
    saved.generation += 1;
    disk.save(saved)?;
    assert!(matches!(
        BOARDS.reopen(0, &mut disk),
        Err(RegisterError::Peer(Error::BadImage))
    ));
    Ok(())
}
