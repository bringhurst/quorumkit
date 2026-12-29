//! Can a store fail after it has published Steve? Keep the next step
//! inside the C register until the save returns. A failed save stops
//! this handle. Reopen the surviving image to see which tag made it.
//! See ABD, section 4, and `QuorumKit.ABD.History.Native`.

use super::peer::{Event, Handle};
use super::{Error, ReadResult, Request, Tag, WriteReceipt, Writers};
use std::fmt;
use std::io;
use std::sync::Arc;

/// One complete register image. Save both fields together.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Image {
    /// Starts at one and advances once per save.
    pub generation: u64,
    /// The exact bytes produced by the native peer.
    pub data: Vec<u8>,
}

/// One peer's storage. Prevent other owners and protect against rollback.
pub trait Store {
    /// Read the latest complete image. Only an empty store returns `None`.
    fn load(&mut self) -> io::Result<Option<Image>>;

    /// Publish the next generation atomically on stable storage.
    /// An error can leave either complete generation on disk.
    fn save(&mut self, image: Image) -> io::Result<()>;
}

/// A test disk that lasts as long as this object.
#[derive(Default)]
pub struct MemoryStore(Option<Image>);

impl Store for MemoryStore {
    fn load(&mut self) -> io::Result<Option<Image>> {
        Ok(self.0.clone())
    }

    fn save(&mut self, image: Image) -> io::Result<()> {
        let current = self.0.as_ref().map_or(0, |image| image.generation);
        if current.checked_add(1) != Some(image.generation) {
            return Err(io::Error::other("unexpected register generation"));
        }

        self.0 = Some(image);
        Ok(())
    }
}

/// A fixed majority group. Every peer agrees on these fields.
#[derive(Clone, Copy, Debug)]
pub struct Options<'a> {
    /// Fresh group name, 1 to 255 bytes.
    pub name: &'a [u8],
    /// Number of peers, from 1 to 64.
    pub peers: u64,
    /// Choose a sole writer or let every peer write.
    pub writers: Writers,
    /// Initial value, at most 65,536 bytes.
    pub initial: &'a [u8],
    /// Agreed value format, 1 to 255 bytes.
    pub encoding: &'a [u8],
}

/// A register event failed. Check the source before retrying.
#[derive(Debug)]
pub enum RegisterError {
    /// A native status, including a refusal before admission.
    Peer(Error),
    /// Opening or saving the disk failed. A save may have succeeded.
    Store(io::Error),
}

impl fmt::Display for RegisterError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Peer(error) => error.fmt(f),
            Self::Store(error) => write!(f, "register store: {error}"),
        }
    }
}

impl std::error::Error for RegisterError {
    fn source(&self) -> Option<&(dyn std::error::Error + 'static)> {
        match self {
            Self::Peer(error) => Some(error),
            Self::Store(error) => Some(error),
        }
    }
}

impl From<Error> for RegisterError {
    fn from(error: Error) -> Self {
        Self::Peer(error)
    }
}

impl From<io::Error> for RegisterError {
    fn from(error: io::Error) -> Self {
        Self::Store(error)
    }
}

/// Which replies does this caller need?
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Phase {
    /// No local call.
    Idle,
    /// Collecting values.
    Query,
    /// Waiting for acknowledgments.
    Copy,
}

/// One observation of local progress.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Status {
    /// The tag on this disk. Another peer may have a newer one.
    pub local: Tag,
    /// Current client phase.
    pub phase: Phase,
    /// Call waiting for replies.
    pub pending: Option<Request>,
}

/// Send a complete packet over an authenticated connection.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Packet {
    /// Destination peer, numbered from zero.
    pub to: u64,
    /// All destinations share one copy of the bytes.
    pub data: Arc<[u8]>,
}

/// A majority saved the requested tag or a later one.
#[derive(Clone, Debug, Eq, PartialEq)]
pub enum Completion {
    /// The pair that finished write-back.
    Read(ReadResult<Vec<u8>>),
    /// Receipt for one write.
    Written(WriteReceipt),
}

/// Effects of one event after any required save. Send each outgoing
/// packet to its destination. Match the answer to the started request.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Step {
    /// New local call, including a call that finished immediately.
    pub started: Option<Request>,
    /// Packets ready for the network.
    pub outgoing: Vec<Packet>,
    /// Answer to a local call.
    pub completed: Option<Completion>,
}

/// One peer on the opening thread. Drop it to release the store.
/// An interrupted write can still take effect.
///
/// ```compile_fail
/// use quorumkit::abd::{MemoryStore, Options};
/// fn open_twice(boards: Options<'_>, disk: &mut MemoryStore) {
///     let first = boards.create(0, disk).unwrap();
///     let second = boards.reopen(0, disk).unwrap();
///     drop(first);
/// }
/// ```
///
/// ```compile_fail
/// use quorumkit::abd::Register;
/// fn send(peer: Register<'static>) {
///     std::thread::spawn(move || drop(peer));
/// }
/// ```
pub struct Register<'a> {
    peer: u64,
    store: &'a mut dyn Store,
    handle: Option<Handle>,
    status: Status,
}

impl Options<'_> {
    /// Create a new peer on an empty store. Never reuse an old identity.
    pub fn create(self, peer: u64, store: &mut dyn Store) -> Result<Register<'_>, RegisterError> {
        if store.load()?.is_some() {
            return Err(io::Error::from(io::ErrorKind::AlreadyExists).into());
        }

        self.open(peer, store, None)
    }

    /// Resume a peer from its latest complete image. Pending calls disappear.
    pub fn reopen(self, peer: u64, store: &mut dyn Store) -> Result<Register<'_>, RegisterError> {
        let image = store
            .load()?
            .ok_or(io::Error::from(io::ErrorKind::NotFound))?;
        self.open(peer, store, Some(&image))
    }

    fn open<'a>(
        self,
        peer: u64,
        store: &'a mut dyn Store,
        image: Option<&Image>,
    ) -> Result<Register<'a>, RegisterError> {
        let (mut handle, save) = Handle::open(self, peer, image)?;
        if let Some(image) = save {
            store.save(image)?;
        }

        let (status, _) = handle.release(peer)?;
        Ok(Register {
            peer,
            store,
            handle: Some(handle),
            status,
        })
    }
}

impl Register<'_> {
    /// Read the local tag and any pending call.
    pub fn status(&self) -> Result<Status, Error> {
        self.handle
            .as_ref()
            .map(|_| self.status)
            .ok_or(Error::Stopped)
    }

    /// Start a read. One peer can finish in this step.
    pub fn begin_read(&mut self) -> Result<Step, RegisterError> {
        self.event(Event::Read)
    }

    /// Start a new write of at most 65,536 bytes.
    pub fn begin_write(&mut self, value: &[u8]) -> Result<Step, RegisterError> {
        self.event(Event::Write(value))
    }

    /// Deliver one packet. Authenticate the sender first. Keep serving
    /// other peers while a local call waits.
    pub fn receive(&mut self, sender: u64, packet: &[u8]) -> Result<Step, RegisterError> {
        self.event(Event::Receive(sender, packet))
    }

    /// Repeat the same request to peers that have yet to reply.
    pub fn retry(&mut self) -> Result<Step, RegisterError> {
        self.event(Event::Retry)
    }

    fn event(&mut self, event: Event<'_>) -> Result<Step, RegisterError> {
        // Take the handle out first. Even if the store panics after it
        // writes, unwinding drops the handle and leaves this peer stopped.
        let mut handle = self.handle.take().ok_or(Error::Stopped)?;
        match handle.stage(event) {
            Err(
                error @ (Error::Busy | Error::NotWriter | Error::Invalid | Error::ValueTooLarge),
            ) => {
                self.handle = Some(handle);
                return Err(error.into());
            }
            Err(error) => return Err(error.into()),
            Ok(Some(image)) => self.store.save(image)?,
            Ok(None) => {}
        }

        let (status, step) = handle.release(self.peer)?;
        self.status = status;
        self.handle = Some(handle);
        Ok(step)
    }
}
