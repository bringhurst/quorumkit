//! Bo sees Moon at B and Steve at C. Which name should he copy?
//! Try [`Simulation::read`] with two doors online. To run the rules
//! one at a time, ask [`Group::select`] for the peer to copy. Wait for
//! [`Group::acknowledged`] before returning those bytes to Bo.
//!
//! See Attiya, Bar-Noy and Dolev, *Sharing Memory Robustly*, section 4.

mod peer;
mod register;
mod simulation;

pub use register::{
    Completion, Image, MemoryStore, Options, Packet, Phase, Register, RegisterError, Status, Step,
    Store,
};
pub use simulation::{Read, Simulation, Write};
use std::ffi::{c_int, c_void};
use std::fmt;
use std::ptr::NonNull;

/// A fixed set of servers numbered from zero.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Group {
    size: u64,
    query_count: u64,
    propagation_count: u64,
}

/// The identity of a value. The host must keep the same bytes with a tag.
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Tag {
    /// The writer reserves this number before sending a new value.
    pub counter: u64,
    /// Peer that reserved the counter.
    pub writer: u64,
}

impl Tag {
    /// Tag shared by every copy of the initial value.
    pub const INITIAL: Self = Self {
        counter: 0,
        writer: 0,
    };
}

/// One operation. Save the sequence before sending the first packet.
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Request {
    /// Peer that started the operation.
    pub owner: u64,
    /// Positive sequence number unique to this owner across restarts.
    pub sequence: u64,
}

/// Who can write a new name? Every door can read and copy a name.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Writers {
    /// This peer alone can write. Peer numbers start at zero.
    One(u64),
    /// Each peer can start a write. It queries a majority first.
    All,
}

impl Writers {
    fn number(self, peers: u64) -> Result<u64, Error> {
        match self {
            Self::One(peer) if peer < peers => Ok(peer),
            Self::One(_) => Err(Error::Invalid),
            Self::All => Ok(u64::MAX),
        }
    }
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

/// One answer to a query. Keep its value bytes at the host.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Report {
    /// Authenticated sender.
    pub peer: u64,
    /// Request the server answered.
    pub request: Request,
    /// Tag on the server's copy.
    pub tag: Tag,
}

/// What one server had on stable storage before replying.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Ack {
    /// Authenticated sender.
    pub peer: u64,
    /// Request the server answered.
    pub request: Request,
    /// Tag the caller asked the server to copy.
    pub requested: Tag,
    /// Tag on disk after processing the request.
    pub saved: Tag,
}

/// What the caller knows about a failed operation.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Error {
    /// Invalid group, request, tag or batch of replies.
    Invalid,
    /// The writer has used its last counter.
    Exhausted,
    /// A tag names two different values.
    Conflict,
    /// A previous call at this door is still pending.
    Busy,
    /// This door refused a write. Take it to the designated writer.
    NotWriter,
    /// The value needs more than 65,536 bytes.
    ValueTooLarge,
    /// Use 1 to 60,000 whole milliseconds.
    InvalidTimeout,
    /// Give this read more time with [`Read::wait`].
    ReadTimeout(Read),
    /// The write can still take effect. Use [`Write::wait`] for its receipt.
    WriteUnknown(Write),
    /// The caller could not decode the bytes from a completed read.
    Decode,
    /// A peer reported a tag this writer has no record of reserving.
    LostReservation,
    /// The saved image is damaged or belongs to another register.
    BadImage,
    /// The host could not open the register or group.
    Unavailable,
    /// The peer or group stopped. A write may have taken effect.
    Stopped,
    /// The native library returned an unexpected status.
    UnexpectedStatus(c_int),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Invalid => f.write_str("invalid ABD input"),
            Self::Exhausted => f.write_str("ABD writer counter exhausted"),
            Self::Conflict => f.write_str("two values for one ABD tag"),
            Self::Busy => f.write_str("wait for the previous call at this door"),
            Self::NotWriter => f.write_str("only the designated writer can write"),
            Self::ValueTooLarge => f.write_str("ABD value exceeds 65,536 bytes"),
            Self::InvalidTimeout => f.write_str("expected 1 to 60,000 whole milliseconds"),
            Self::ReadTimeout(_) => f.write_str("the read is still waiting for replies"),
            Self::WriteUnknown(_) => f.write_str("the write may have reached a majority"),
            Self::Decode => f.write_str("could not decode the value"),
            Self::LostReservation => f.write_str("ABD writer lost its reservation"),
            Self::BadImage => f.write_str("invalid ABD image"),
            Self::Unavailable => f.write_str("could not open ABD"),
            Self::Stopped => f.write_str("ABD stopped. A write may have taken effect"),
            Self::UnexpectedStatus(status) => write!(f, "unexpected ABD status {status}"),
        }
    }
}

impl std::error::Error for Error {}

// Match quorumkit/abd.h. Read the status as an integer so an unknown
// value can never create an invalid Rust enum.
const INCOMPLETE: c_int = 2;

fn check(status: c_int) -> Result<(), Error> {
    match status {
        0 => Ok(()),
        1 => Err(Error::Invalid),
        3 => Err(Error::Exhausted),
        4 => Err(Error::Conflict),
        5 => Err(Error::Busy),
        6 => Err(Error::NotWriter),
        7 => Err(Error::LostReservation),
        8 => Err(Error::BadImage),
        9 => Err(Error::Unavailable),
        10 => Err(Error::Stopped),
        other => Err(Error::UnexpectedStatus(other)),
    }
}

impl Group {
    /// Check that every query meets every write-back in this group of 1 to 64 servers.
    pub fn new(size: u64, query_count: u64, propagation_count: u64) -> Result<Self, Error> {
        let group = Self {
            size,
            query_count,
            propagation_count,
        };

        // SAFETY: The C function takes the complete group by value.
        if unsafe { quorumkit_abd_valid(group) } {
            Ok(group)
        } else {
            Err(Error::Invalid)
        }
    }

    /// Choose an authorized writer's next tag. Pass the last reservation and the
    /// query result. A sole writer can pass [`Tag::INITIAL`] for the observation.
    /// Save the returned counter before using it.
    pub fn successor(self, writer: u64, reserved: u64, observed: Tag) -> Result<Tag, Error> {
        let mut next = Tag::INITIAL;

        // SAFETY: C borrows the only reference to next for this call.
        check(unsafe { quorumkit_abd_successor(self, writer, reserved, observed, &mut next) })?;

        Ok(next)
    }

    /// Should the server replace its stored tag and bytes? Compare the exact
    /// values for `same_value`. Finish the save before acknowledging a change.
    pub fn should_replace(
        self,
        stored: Tag,
        incoming: Tag,
        same_value: bool,
    ) -> Result<bool, Error> {
        let mut replace = false;

        // SAFETY: C writes one bool and keeps no pointer to it.
        check(unsafe { quorumkit_abd_install(self, stored, incoming, same_value, &mut replace) })?;

        Ok(replace)
    }

    /// Return the peer whose tag and bytes to copy, or `None` while waiting.
    /// Keep one report per sender. Check that equal tags have identical bytes.
    pub fn select(self, request: Request, reports: &[Report]) -> Result<Option<u64>, Error> {
        let mut source = 0;

        // SAFETY: The slice covers count reports and stays live until C returns.
        // C skips empty slices and writes only to the separate source field.
        let status = unsafe {
            quorumkit_abd_select(self, request, reports.as_ptr(), reports.len(), &mut source)
        };
        if status == INCOMPLETE {
            return Ok(None);
        }

        check(status)?;
        Ok(Some(source))
    }

    /// Return `true` when enough distinct servers have saved this tag or a later one.
    pub fn acknowledged(
        self,
        request: Request,
        requested: Tag,
        replies: &[Ack],
    ) -> Result<bool, Error> {
        // SAFETY: C borrows the slice for this call and reads nothing at length zero.
        let status = unsafe {
            quorumkit_abd_acknowledged(self, request, requested, replies.as_ptr(), replies.len())
        };
        if status == INCOMPLETE {
            return Ok(false);
        }

        check(status)?;
        Ok(true)
    }
}

// A C input borrows one slice for one call. An output belongs to the
// handle until the next event. See quorumkit/abd/register.h.
#[repr(C)]
struct Bytes {
    data: *const u8,
    size: usize,
}

impl Bytes {
    fn borrow(data: &[u8]) -> Self {
        Self {
            data: data.as_ptr(),
            size: data.len(),
        }
    }

    fn value(data: &[u8]) -> Result<Self, Error> {
        if data.len() > 65_536 {
            return Err(Error::ValueTooLarge);
        }

        Ok(Self::borrow(data))
    }

    // Pass the handle that returned these bytes. Keep it idle until
    // the borrow ends. A zero-length value can have a null pointer.
    unsafe fn view(self, _owner: &NonNull<c_void>) -> &[u8] {
        if self.size == 0 {
            return &[];
        }

        // SAFETY: The caller holds the handle that owns these contiguous
        // initialized bytes. The C API caps every record below 132 KiB.
        unsafe { std::slice::from_raw_parts(self.data, self.size) }
    }
}

#[link(name = "quorumkit_native")]
unsafe extern "C" {
    fn quorumkit_abd_valid(group: Group) -> bool;
    fn quorumkit_abd_successor(
        group: Group,
        writer: u64,
        reserved: u64,
        observed: Tag,
        next: *mut Tag,
    ) -> c_int;
    fn quorumkit_abd_install(
        group: Group,
        stored: Tag,
        incoming: Tag,
        same_value: bool,
        replace: *mut bool,
    ) -> c_int;
    fn quorumkit_abd_select(
        group: Group,
        request: Request,
        reports: *const Report,
        count: usize,
        source: *mut u64,
    ) -> c_int;
    fn quorumkit_abd_acknowledged(
        group: Group,
        request: Request,
        requested: Tag,
        replies: *const Ack,
        count: usize,
    ) -> c_int;
}
