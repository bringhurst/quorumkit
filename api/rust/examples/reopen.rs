//! Did the disk save Steve before the write failed?

use quorumkit::abd::{Completion, Image, MemoryStore, Options, RegisterError, Store, Writers};
use std::io;

#[derive(Default)]
struct DoorDisk {
    disk: MemoryStore,
    fail_next: bool,
}

impl Store for DoorDisk {
    fn load(&mut self) -> io::Result<Option<Image>> {
        self.disk.load()
    }

    fn save(&mut self, image: Image) -> io::Result<()> {
        // Let the new image reach disk before the caller loses contact.
        self.disk.save(image)?;

        if self.fail_next {
            self.fail_next = false;
            return Err(io::Error::other("Lost contact after the write"));
        }

        Ok(())
    }
}

fn main() -> Result<(), RegisterError> {
    let sign = Options {
        name: b"sign",
        peers: 1,
        writers: Writers::One(0),
        initial: b"Gale",
        encoding: b"bytes",
    };
    let mut disk = DoorDisk::default();
    sign.create(0, &mut disk)?;

    disk.fail_next = true;
    {
        let mut alice = sign.reopen(0, &mut disk)?;
        match alice.begin_write(b"Steve") {
            Err(RegisterError::Store(error)) => println!("{error}"),
            Err(error) => return Err(error),
            Ok(_) => println!("Alice got a receipt"),
        }
    }

    // Alice has released the disk. Only its last image can tell Bob what survived.
    let mut bob = sign.reopen(0, &mut disk)?;
    if let Some(Completion::Read(answer)) = bob.begin_read()?.completed {
        println!("After restart: {}", String::from_utf8_lossy(&answer.value));
    }
    Ok(())
}
