//! What does a write timeout tell Ada? She may have put Steve on the
//! sign. Keep the call so she can wait for the same receipt later.
//! See Attiya, Bar-Noy and Dolev, section 4, and Lynch and Shvartsman,
//! section 4.1, for the two writer policies.

mod native;

use super::{Error, Request, Tag};
use crate::{Codec, milliseconds};
use native::{Call, Shop};
use std::marker::PhantomData;
use std::time::Duration;

/// Who can write a new name? Every door can read and copy a name.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Writers {
    /// This peer alone can write. Peer numbers start at zero.
    One(u64),
    /// Each peer can start a write. It queries a majority first.
    All,
}

/// The pair selected by a read. A server can already have a later tag.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct ReadResult<T> {
    /// Which read finished write-back.
    pub request: Request,
    /// The tag the reader sent on its second trip.
    pub tag: Tag,
    /// The name that went with that tag.
    pub value: T,
}

/// A majority has saved this tag or a later one.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct WriteReceipt {
    /// Which write received the acknowledgments.
    pub request: Request,
    /// The tag reserved by that writer.
    pub tag: Tag,
}

/// A read in one shop. A crash or a newer call at this door ends its life.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[must_use = "wait for the read to finish write-back"]
pub struct Read(Call);

impl Read {
    /// Wait for the original read. The returned value belongs to the caller.
    pub fn wait<T: Codec>(self, shop: &mut Simulation<T>) -> Result<ReadResult<T>, Error> {
        let answer = shop
            .group
            .wait(self.0, shop.timeout_ms)?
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
    pub fn wait<T: Codec>(self, shop: &mut Simulation<T>) -> Result<WriteReceipt, Error> {
        let answer = shop
            .group
            .wait(self.0, shop.timeout_ms)?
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
/// runs the whole group. Dropping the shop discards the in-memory disks.
///
/// ```
/// use quorumkit::abd::{Error, Simulation, Writers};
///
/// let mut shop = Simulation::new(Writers::All, String::from("Moon"))?;
/// let ada = shop.begin_write(0, "Steve")?;
/// let bo = shop.begin_write(1, "Shirley")?;
///
/// assert_eq!(ada.wait(&mut shop)?.tag.counter, 1);
/// assert_eq!(bo.wait(&mut shop)?.tag.counter, 1);
/// assert_eq!(shop.read(2)?, "Shirley");
/// # Ok::<(), Error>(())
/// ```
///
/// Keep the shop on the opening thread.
///
/// ```compile_fail
/// use quorumkit::abd::{Simulation, Writers};
/// let shop = Simulation::new(Writers::One(0), 0_i64).unwrap();
/// std::thread::spawn(move || drop(shop));
/// ```
pub struct Simulation<T> {
    group: Shop,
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
        let group = Shop::open(peers, seed, writers, &initial.encode())?;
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
