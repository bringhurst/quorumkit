//! Will A's old reply finish B's new write? The C host has saved
//! counter three. Change the sign again and delay the new copy.

use quorumkit::abd::{Image, Options, RegisterError, Request, Step, Store, Tag, Writers};
use std::{env, fs, io};

// The parent holds both directory locks for this clean handoff.
struct Disk(&'static str);

impl Store for Disk {
    fn load(&mut self) -> io::Result<Option<Image>> {
        let record = fs::read(self.0)?;
        let (number, body) = record.split_at(8);

        Ok(Some(Image {
            generation: u64::from_be_bytes(number.try_into().unwrap()),
            data: body.to_vec(),
        }))
    }

    fn save(&mut self, image: Image) -> io::Result<()> {
        assert_eq!(image.generation, self.load()?.unwrap().generation + 1);

        let mut record = image.generation.to_be_bytes().to_vec();
        record.extend(image.data);

        let next = format!("{}.next", self.0);
        fs::write(&next, record)?;
        fs::rename(next, self.0)
    }
}

fn packet(step: &Step, to: u64) -> &[u8] {
    let [message] = step.outgoing.as_slice() else {
        panic!("expected one packet for {to}");
    };
    assert_eq!(message.to, to);
    &message.data
}

fn main() -> Result<(), RegisterError> {
    let config = Options {
        name: b"doors",
        peers: 2,
        writers: Writers::All,
        initial: b"Gale",
        encoding: b"bytes",
    };
    let mut first = Disk("first/image");
    let mut a = config.reopen(0, &mut first)?;
    if env::args().nth(1).as_deref() == Some("serve") {
        let step = a.receive(1, &fs::read("request")?)?;
        fs::write("response", packet(&step, 1))?;
        return Ok(());
    }

    let mut second = Disk("second/image");
    let mut b = config.reopen(1, &mut second)?;
    assert_eq!(a.status()?.local, b.status()?.local);

    let ask = b.begin_write(&vec![0xff; 65536])?;
    let report = a.receive(1, packet(&ask, 0))?;
    let copy = b.receive(0, packet(&report, 1))?;

    let old = b.receive(0, &fs::read("old-ack")?)?;
    assert!(old.completed.is_none());
    assert_eq!(
        b.status()?.pending,
        Some(Request {
            owner: 1,
            sequence: 3
        })
    );
    assert_eq!(
        b.status()?.local,
        Tag {
            counter: 4,
            writer: 1
        }
    );
    assert_eq!(b.retry()?.outgoing, copy.outgoing);

    fs::write("large-copy", packet(&copy, 0))?;
    Ok(())
}
