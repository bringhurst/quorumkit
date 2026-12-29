//! What does a write timeout tell Alice? She may have put Steve on the
//! sign. Keep the call so she can wait for the same receipt later.
//! See Attiya, Bar-Noy and Dolev, section 4, and Lynch and Shvartsman,
//! section 4.1, for the two writer policies.

mod native;

use super::{Error, ReadResult, WriteReceipt, Writers};
use crate::{Codec, milliseconds};
use native::{Boards, Call};
use std::marker::PhantomData;
use std::time::Duration;

/// A read at one door. A crash or a newer call there ends its life.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[must_use = "wait for the read to finish write-back"]
pub struct Read(Call);

impl Read {
    /// Wait for the original read. The returned value belongs to the caller.
    pub fn wait<T: Codec>(self, boards: &mut Simulation<T>) -> Result<ReadResult<T>, Error> {
        let answer = boards
            .group
            .wait(self.0, boards.timeout_ms)?
            .ok_or(Error::ReadTimeout(self))?;

        let bytes = answer.value.ok_or(Error::Stopped)?;
        Ok(ReadResult {
            request: self.0.request,
            tag: answer.tag,
            value: T::decode(bytes).ok_or(Error::Decode)?,
        })
    }
}

/// An admitted write. Dropping this number leaves the write in flight.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[must_use = "wait for the write receipt"]
pub struct Write(Call);

impl Write {
    /// Wait for this receipt until a crash or another call at the same door.
    pub fn wait<T: Codec>(self, boards: &mut Simulation<T>) -> Result<WriteReceipt, Error> {
        let answer = boards
            .group
            .wait(self.0, boards.timeout_ms)?
            .ok_or(Error::WriteUnknown(self))?;
        if answer.value.is_some() {
            return Err(Error::Stopped);
        }

        Ok(WriteReceipt {
            request: self.0.request,
            tag: answer.tag,
        })
    }
}

/// One register with a virtual clock and a disk at each door. A wait
/// runs the whole group. Dropping the simulation discards the in-memory disks.
///
/// ```
/// use quorumkit::abd::{Error, Simulation, Writers};
///
/// let mut boards = Simulation::new(Writers::All, String::from("Gale"))?;
/// // Start both writes before waiting. With this seed both writers see counter zero.
/// let alice = boards.begin_write(0, "Steve")?;
/// let bob = boards.begin_write(1, "Shirley")?;
///
/// assert_eq!(alice.wait(&mut boards)?.tag.counter, 1);
/// assert_eq!(bob.wait(&mut boards)?.tag.counter, 1);
/// // Both counters are one. Bob's higher writer number breaks the tie.
/// assert_eq!(boards.read(2)?, "Shirley");
/// # Ok::<(), Error>(())
/// ```
///
/// Keep the simulation on the opening thread.
///
/// ```compile_fail
/// use quorumkit::abd::{Simulation, Writers};
/// let boards = Simulation::new(Writers::One(0), 0_i64).unwrap();
/// std::thread::spawn(move || drop(boards));
/// ```
pub struct Simulation<T> {
    group: Boards,
    timeout_ms: u64,
    values: PhantomData<T>,
}

impl<T: Codec> Simulation<T> {
    /// Open three doors with seed 42.
    pub fn new(writers: Writers, initial: T) -> Result<Self, Error> {
        Self::seeded(3, 42, writers, initial)
    }

    /// Open 1 to 64 doors. Repeat the seed and calls to repeat the delays.
    pub fn seeded(peers: u64, seed: u64, writers: Writers, initial: T) -> Result<Self, Error> {
        let group = Boards::open(peers, seed, writers, &initial.encode())?;
        Ok(Self {
            group,
            timeout_ms: 10_000,
            values: PhantomData,
        })
    }

    /// Give each wait 1 to 60,000 whole milliseconds. The default is 10,000.
    pub fn set_timeout(&mut self, timeout: Duration) -> Result<(), Error> {
        self.timeout_ms = milliseconds(timeout).ok_or(Error::InvalidTimeout)?;
        Ok(())
    }

    /// Query a majority and finish write-back before returning the value.
    pub fn read(&mut self, peer: u64) -> Result<T, Error> {
        Ok(self.read_with_tag(peer)?.value)
    }

    /// Get the tag and request number along with the value.
    pub fn read_with_tag(&mut self, peer: u64) -> Result<ReadResult<T>, Error> {
        self.begin_read(peer)?.wait(self)
    }

    /// Wait for a receipt. [`Error::WriteUnknown`] carries the original write.
    pub fn write(&mut self, peer: u64, value: impl Into<T>) -> Result<WriteReceipt, Error> {
        self.begin_write(peer, value)?.wait(self)
    }

    /// Start a read. Call [`Read::wait`] to run the group until it finishes.
    pub fn begin_read(&mut self, peer: u64) -> Result<Read, Error> {
        Ok(Read(self.group.begin_read(peer)?))
    }

    /// Start a write. Call [`Write::wait`] to collect its receipt.
    pub fn begin_write(&mut self, peer: u64, value: impl Into<T>) -> Result<Write, Error> {
        Ok(Write(self.group.begin_write(peer, &value.into().encode())?))
    }

    /// Lose the local call and answer. Packets in flight can still arrive.
    pub fn crash(&mut self, peer: u64) -> Result<(), Error> {
        self.group.crash(peer)
    }

    /// Reopen this door from its saved state.
    pub fn restart(&mut self, peer: u64) -> Result<(), Error> {
        self.group.restart(peer)
    }
}
