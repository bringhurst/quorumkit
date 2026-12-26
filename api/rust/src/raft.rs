//! Ada pays $3. Can the cashier remember her sale after a crash?
//!
//! Open a [`Simulation`], wait for its leader and submit the sale. Ask
//! the next leader for a quorum read. The $3 should still be in the till.
//! See Ongaro's thesis, sections 3.6 and 6.4.
//!
//! ```
//! use quorumkit::raft::{Error, Simulation};
//!
//! let mut shop = Simulation::new(0, |total: &mut i64, price: i64| *total += price)?;
//! let mut leader = shop.wait_for_leader()?;
//! let ada = leader.submit(3)?;
//!
//! let stopped = leader.crash()?;
//! assert_eq!(*shop.wait_for_leader()?.read_with_quorum()?, 3);
//! assert_eq!(*shop.restart(&stopped)?.read_at_least(ada.position)?, 3);
//! # Ok::<(), Error>(())
//! ```

mod native;

use native::{Group, Peer};
use std::fmt;
use std::time::Duration;

/// What the caller knows when a simulation call fails.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Error {
    /// Invalid voter count, stale voter or position from another group.
    Invalid,
    /// Use a whole number of milliseconds from 1 to 60,000.
    InvalidTimeout,
    /// The encoded command exceeds 65,536 bytes.
    CommandTooLarge,
    /// The voter refused the call. Wait for a new leader.
    NotLeader,
    /// A read or election ran out of virtual time.
    TimedOut,
    /// The leader took the order. It may still commit. Check before retrying.
    OutcomeUnknown,
    /// The application could not decode a committed order. The group stopped.
    Decode,
    /// A driver or the application failed. An order may have committed.
    Stopped,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            Self::Invalid => "invalid Raft group, voter or position",
            Self::InvalidTimeout => "expected 1 to 60,000 whole milliseconds",
            Self::CommandTooLarge => "Raft command exceeds 65,536 bytes",
            Self::NotLeader => "this voter is not the leader",
            Self::TimedOut => "ran out of virtual time",
            Self::OutcomeUnknown => "the order may still commit",
            Self::Decode => "could not decode a committed order",
            Self::Stopped => "the Raft simulation has stopped",
        })
    }
}

impl std::error::Error for Error {}

/// The bytes each voter receives on the first sale and again on replay.
/// A command must have the same meaning every time it is decoded.
pub trait Command: Sized {
    /// Encode one order in at most 65,536 bytes.
    fn encode(self) -> Vec<u8>;

    /// Recover one order or return `None` to stop the simulation.
    fn decode(bytes: &[u8]) -> Option<Self>;
}

impl Command for i64 {
    fn encode(self) -> Vec<u8> {
        self.to_be_bytes().to_vec()
    }

    fn decode(bytes: &[u8]) -> Option<Self> {
        Some(Self::from_be_bytes(bytes.try_into().ok()?))
    }
}

impl Command for String {
    fn encode(self) -> Vec<u8> {
        self.into_bytes()
    }

    fn decode(bytes: &[u8]) -> Option<Self> {
        std::str::from_utf8(bytes).ok().map(str::to_owned)
    }
}

impl Command for Vec<u8> {
    fn encode(self) -> Vec<u8> {
        self
    }

    fn decode(bytes: &[u8]) -> Option<Self> {
        Some(bytes.to_vec())
    }
}

/// One committed order in a particular simulation.
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Position {
    group: u64,
    term: u64,
    index: u64,
}

impl Position {
    /// The term in which a leader appended this order.
    pub fn term(self) -> u64 {
        self.term
    }

    /// Log index, including entries that carry no order.
    pub fn index(self) -> u64 {
        self.index
    }
}

/// What the leader returned after applying a committed order.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Receipt<R> {
    /// The result of this order at the leader.
    pub result: R,
    /// Ask another voter to [`read_at_least`](Voter::read_at_least) this far.
    pub position: Position,
}

fn milliseconds(timeout: Duration) -> Result<u64, Error> {
    let ms = u64::try_from(timeout.as_millis()).map_err(|_| Error::InvalidTimeout)?;
    if !(1..=60_000).contains(&ms) || timeout != Duration::from_millis(ms) {
        return Err(Error::InvalidTimeout);
    }

    Ok(ms)
}

type Rule<S, C, R> = Box<dyn Fn(&mut S, C) -> R>;

/// A fixed group of Raft voters with a virtual clock and in-memory disks.
/// Each voter needs an independent clone of the initial state. The rule
/// must give the same answer on replay. Keep I/O outside it. A panic during
/// application stops the group. Dropping the simulation discards its disks.
///
/// The native group belongs to its opening thread.
///
/// ```compile_fail
/// use quorumkit::raft::Simulation;
/// let shop = Simulation::new(0, |sum: &mut i64, n: i64| *sum += n).unwrap();
/// std::thread::spawn(move || drop(shop));
/// ```
pub struct Simulation<S, C, R> {
    group: Option<Group>,
    initial: S,
    states: Vec<S>,
    apply: Rule<S, C, R>,
    timeout_ms: u64,
}

impl<S: Clone, C: Command, R> Simulation<S, C, R> {
    /// Open three voters with seed 42. Call [`Self::wait_for_leader`] to begin.
    pub fn new(initial: S, apply: impl Fn(&mut S, C) -> R + 'static) -> Result<Self, Error> {
        Self::seeded(3, 42, initial, apply)
    }

    /// Open 1 to 64 voters, numbered from zero. Repeat the seed and calls
    /// to repeat the elections and message delays.
    pub fn seeded(
        voters: u64,
        seed: u64,
        initial: S,
        apply: impl Fn(&mut S, C) -> R + 'static,
    ) -> Result<Self, Error> {
        let group = Group::open(voters, seed)?;
        let states = vec![initial.clone(); voters as usize];

        Ok(Self {
            group: Some(group),
            initial,
            states,
            apply: Box::new(apply),
            timeout_ms: 10_000,
        })
    }

    /// Set the wait for an election and the default for new voter handles.
    /// The initial wait is ten virtual seconds.
    pub fn set_timeout(&mut self, timeout: Duration) -> Result<(), Error> {
        self.timeout_ms = milliseconds(timeout)?;
        Ok(())
    }

    /// Wait for the leader to apply its opening entry.
    pub fn wait_for_leader(&mut self) -> Result<Voter<'_, S, C, R>, Error> {
        let ms = self.timeout_ms;
        self.open_voter(|group| group.leader(ms))
    }

    /// Borrow a running voter by number, starting at zero.
    pub fn voter(&mut self, number: u64) -> Result<Voter<'_, S, C, R>, Error> {
        self.open_voter(|group| group.voter(number))
    }

    /// Reopen one voter on its surviving disk. Wait for replay with
    /// [`Voter::read_at_least`]. A second restart needs a new crash.
    pub fn restart(&mut self, stopped: &CrashedVoter) -> Result<Voter<'_, S, C, R>, Error> {
        self.open_voter(|group| group.restart(stopped.0))
    }

    fn open_voter(
        &mut self,
        call: impl FnOnce(&mut Group) -> Result<Peer, Error>,
    ) -> Result<Voter<'_, S, C, R>, Error> {
        let peer = self.advance(call)?;
        Ok(Voter {
            peer,
            timeout_ms: self.timeout_ms,
            shop: self,
        })
    }

    fn advance<T>(
        &mut self,
        call: impl FnOnce(&mut Group) -> Result<T, Error>,
    ) -> Result<T, Error> {
        self.run(call, |_, _, _, _| {})
    }

    // Take the group out first. If decoding fails or the rule panics, Drop
    // closes it. A half-applied till must never serve the next customer.
    fn run<T>(
        &mut self,
        call: impl FnOnce(&mut Group) -> Result<T, Error>,
        mut applied: impl FnMut(&T, Peer, Position, R),
    ) -> Result<T, Error> {
        let mut group = self.group.take().ok_or(Error::Stopped)?;
        let reply = call(&mut group);

        // Even a timeout can deliver earlier orders to several voters.
        while let Some(entry) = group.next()? {
            let command = C::decode(entry.command).ok_or(Error::Decode)?;
            let state = &mut self.states[entry.peer.number as usize];
            let result = (self.apply)(state, command);

            if let Ok(output) = &reply {
                applied(output, entry.peer, entry.position, result);
            }
        }

        self.group = Some(group);
        reply
    }
}

/// A stopped cashier. Give this to [`Simulation::restart`] in the same shop.
#[derive(Debug)]
pub struct CrashedVoter(Peer);

/// A running voter. Operations advance the whole simulation, so only one
/// voter can borrow it at a time. A crash consumes the handle.
///
/// ```compile_fail
/// use quorumkit::raft::Simulation;
/// let mut shop = Simulation::new(0, |sum: &mut i64, n: i64| *sum += n).unwrap();
/// let mut leader = shop.wait_for_leader().unwrap();
/// let stopped = leader.crash().unwrap();
/// leader.submit(3).unwrap();
/// ```
pub struct Voter<'a, S, C, R> {
    shop: &'a mut Simulation<S, C, R>,
    peer: Peer,
    timeout_ms: u64,
}

impl<S: Clone, C: Command, R> Voter<'_, S, C, R> {
    /// This voter's number stays the same across restarts.
    pub fn number(&self) -> u64 {
        self.peer.number
    }

    /// Set the wait for calls through this handle only.
    pub fn set_timeout(&mut self, timeout: Duration) -> Result<(), Error> {
        self.timeout_ms = milliseconds(timeout)?;
        Ok(())
    }

    /// Wait for the leader to commit and apply the order. A follower
    /// returns [`Error::NotLeader`]. After [`Error::OutcomeUnknown`], check
    /// the order before retrying. It may still commit.
    pub fn submit(&mut self, command: impl Into<C>) -> Result<Receipt<R>, Error> {
        let data = command.into().encode();
        if data.len() > 65_536 {
            return Err(Error::CommandTooLarge);
        }

        let mut receipt = None;
        self.shop.run(
            |group| group.submit(self.peer, &data, self.timeout_ms),
            |wanted, peer, position, result| {
                if peer == self.peer && position == *wanted {
                    receipt = Some(Receipt { result, position });
                }
            },
        )?;

        receipt.ok_or_else(|| {
            self.shop.group = None;
            Error::Stopped
        })
    }

    /// Ask a fresh majority to confirm leadership and read the current state.
    pub fn read_with_quorum(&mut self) -> Result<&S, Error> {
        self.shop
            .advance(|group| group.read_with_quorum(self.peer, self.timeout_ms))?;
        Ok(&self.shop.states[self.peer.number as usize])
    }

    /// Wait for this voter to apply through the receipt. Later orders can
    /// appear too. This read makes no freshness check.
    pub fn read_at_least(&mut self, position: Position) -> Result<&S, Error> {
        self.shop
            .advance(|group| group.read_at_least(self.peer, position, self.timeout_ms))?;
        Ok(&self.shop.states[self.peer.number as usize])
    }

    /// Cut the power. Only the disk and messages in flight survive.
    pub fn crash(self) -> Result<CrashedVoter, Error> {
        let initial = self.shop.initial.clone();
        self.shop.advance(|group| group.crash(self.peer))?;
        self.shop.states[self.peer.number as usize] = initial;
        Ok(CrashedVoter(self.peer))
    }
}
