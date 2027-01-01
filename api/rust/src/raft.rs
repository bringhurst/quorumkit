//! Alice pays $3 and the front desk loses power. Who remembers the fee?
//!
//! Open a [`Simulation`], wait for its leader and submit the payment. Ask
//! the next leader for a quorum read. The fee book should still show $3.
//! See Ongaro's thesis, sections 3.6 and 6.4.
//!
//! Enable `raft-peer` to run a durable `Peer` with TLS or a custom transport.
//! Build the matching SDK with `QUORUMKIT_BUILD_RAFT_PEER=ON`.
//!
//! ```
//! use quorumkit::raft::{Error, Simulation};
//!
//! let mut simulation = Simulation::new(0, |total: &mut i64, fee: i64| *total += fee)?;
//! let mut leader = simulation.wait_for_leader()?;
//! let alice = leader.submit(3)?;
//!
//! let stopped = leader.crash()?;
//! assert_eq!(*simulation.wait_for_leader()?.read_with_quorum()?, 3);
//! assert_eq!(*simulation.restart(&stopped)?.read_at_least(alice.position)?, 3);
//! # Ok::<(), Error>(())
//! ```

mod native;
#[cfg(feature = "raft-peer")]
mod peer;
mod voters;

use crate::{Codec, milliseconds};
use native::Group;
#[cfg(feature = "raft-peer")]
pub use peer::{
    ApplicationProgress, Applied, Backup, BackupError, BackupOptions, CommitPosition, Diagnostics,
    Entry, ImageStep, InstallPublication, InstallStep, Installations, LogPosition, LogProgress,
    LogSize, LogUsage, Membership, MembershipRead, OfferOutcome, Peer, PeerError, QuorumRead,
    Request, SaveResult, SeedCheck, SeedError, SeedMode, SeedOptions, SeedReceipt, SnapshotAction,
    SnapshotAdmission, SnapshotCheck, SnapshotGrace, SnapshotInterest, SnapshotLimits,
    SnapshotPlace, SnapshotPlan, SnapshotPolicy, SnapshotPool, SnapshotRate, SnapshotRequest,
    SnapshotSave, SnapshotSaves, SnapshotSkip, SnapshotTicket, SnapshotTransfers, SnapshotWait,
    StateMachine, Status, SuffixDecision, Ticket, TransferLimits, TransferPool, TransferUsage,
    VoterChange, Write, WriteOutcome, restore_seed,
};
use std::fmt;
use std::ops::RangeInclusive;
use std::time::Duration;
pub use voters::Voters;

const NAME_BYTES: RangeInclusive<usize> = 1..=256;
const VOTER_COUNT: RangeInclusive<usize> = 1..=512;

/// What the caller knows when a voter list or simulation call fails.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Error {
    /// Invalid voter list or count, stale voter or position from another group.
    Invalid,
    /// Use a whole number of milliseconds from 1 to 60,000.
    InvalidTimeout,
    /// The encoded command exceeds 65,536 bytes.
    CommandTooLarge,
    /// The voter refused the call. Wait for a new leader.
    NotLeader,
    /// A read or election ran out of virtual time.
    TimedOut,
    /// The leader took the command. It may still commit. Check before retrying.
    OutcomeUnknown,
    /// The application could not decode a command or snapshot. The group stopped.
    Decode,
    /// A driver or the application failed. A command may have committed.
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
            Self::OutcomeUnknown => "the command may still commit",
            Self::Decode => "could not decode a Raft command or snapshot",
            Self::Stopped => "the Raft simulation has stopped",
        })
    }
}

impl std::error::Error for Error {}

/// One committed command in a particular simulation.
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Position {
    group: u64,
    term: u64,
    index: u64,
}

impl Position {
    /// The term in which a leader appended this command.
    pub fn term(self) -> u64 {
        self.term
    }

    /// Log index, including entries that carry no command.
    pub fn index(self) -> u64 {
        self.index
    }
}

/// What the leader returned after applying a committed command.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Receipt<R> {
    /// The result of this command at the leader.
    pub result: R,
    /// Ask another voter to [`read_at_least`](Voter::read_at_least) this far.
    pub position: Position,
}

type Rule<S, C, R> = Box<dyn Fn(&mut S, C) -> R>;
type DecodeSnapshot<S> = fn(&[u8]) -> Option<S>;

/// A fixed group of Raft voters with a virtual clock and in-memory disks.
/// Give each voter its own copy of the initial state. The rule
/// must give the same answer on replay. Keep I/O outside it. A panic during
/// application stops the group. Dropping the simulation discards its disks.
///
/// The native group belongs to its opening thread.
///
/// ```compile_fail
/// use quorumkit::raft::Simulation;
/// let simulation = Simulation::new(0, |sum: &mut i64, n: i64| *sum += n).unwrap();
/// std::thread::spawn(move || drop(simulation));
/// ```
pub struct Simulation<S, C, R> {
    group: Option<Group>,
    initial: S,
    states: Vec<S>,
    apply: Rule<S, C, R>,
    decode_snapshot: Option<DecodeSnapshot<S>>,
    timeout_ms: u64,
}

impl<S: Clone, C: Codec, R> Simulation<S, C, R> {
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
            decode_snapshot: None,
            timeout_ms: 10_000,
        })
    }

    /// Set the wait for an election and the default for new voter handles.
    /// The initial wait is ten virtual seconds.
    pub fn set_timeout(&mut self, timeout: Duration) -> Result<(), Error> {
        self.timeout_ms = milliseconds(timeout).ok_or(Error::InvalidTimeout)?;
        Ok(())
    }

    /// Wait for the leader to apply its opening entry.
    pub fn wait_for_leader(&mut self) -> Result<Voter<'_, S, C, R>, Error> {
        let ms = self.timeout_ms;
        self.open_voter(|group| group.leader(ms))
    }

    /// Count queued requests and replies. A crash leaves these packets on the wire.
    pub fn packets_in_flight(&self) -> Result<u64, Error> {
        self.group.as_ref().ok_or(Error::Stopped)?.in_flight()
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
        call: impl FnOnce(&mut Group) -> native::Call,
    ) -> Result<Voter<'_, S, C, R>, Error> {
        let peer = self.advance(call)?.0.peer;
        Ok(Voter {
            peer,
            timeout_ms: self.timeout_ms,
            simulation: self,
        })
    }

    // Take the group out first. If decoding fails or the rule panics, Drop
    // closes it. A voter that missed a command can no longer answer a read.
    fn advance(
        &mut self,
        call: impl FnOnce(&mut Group) -> native::Call,
    ) -> Result<(native::Reply, Option<R>), Error> {
        let mut group = self.group.take().ok_or(Error::Stopped)?;
        let mut call = call(&mut group);
        let mut candidate = None;
        let mut answer = None;

        while call.pending() {
            let event = group.pending()?;
            let state = &mut self.states[event.voter];
            match event.work {
                native::Work::Apply { command, submitted } => {
                    let command = C::decode(command).ok_or(Error::Decode)?;
                    let result = (self.apply)(state, command);
                    if submitted {
                        answer = Some(result);
                    }
                }
                native::Work::Validate(bytes) => {
                    let decode = self.decode_snapshot.ok_or(Error::Decode)?;
                    candidate = Some(decode(bytes).ok_or(Error::Decode)?);
                }
                native::Work::Activate => {
                    *state = candidate.take().ok_or(Error::Stopped)?;
                }
            }

            // The event's bytes expire when the owner resumes the wait.
            let ticket = event.ticket;
            call = group.finish(ticket);
        }

        self.group = Some(group);
        Ok((call.result()?, answer))
    }
}

/// A stopped voter. Call [`Simulation::restart`] in the same simulation.
#[derive(Debug)]
pub struct CrashedVoter(native::Peer);

/// A running voter. Operations advance the whole simulation, so only one
/// voter can borrow it at a time. A crash consumes the handle.
///
/// ```compile_fail
/// use quorumkit::raft::Simulation;
/// let mut simulation = Simulation::new(0, |sum: &mut i64, n: i64| *sum += n).unwrap();
/// let mut leader = simulation.wait_for_leader().unwrap();
/// let stopped = leader.crash().unwrap();
/// leader.submit(3).unwrap();
/// ```
pub struct Voter<'a, S, C, R> {
    simulation: &'a mut Simulation<S, C, R>,
    peer: native::Peer,
    timeout_ms: u64,
}

impl<S: Clone, C: Codec, R> Voter<'_, S, C, R> {
    /// This voter's number stays the same across restarts.
    pub fn number(&self) -> u64 {
        self.peer.number
    }

    /// Set the wait for calls through this handle only.
    pub fn set_timeout(&mut self, timeout: Duration) -> Result<(), Error> {
        self.timeout_ms = milliseconds(timeout).ok_or(Error::InvalidTimeout)?;
        Ok(())
    }

    /// Wait for the leader to commit and apply the command. A follower
    /// returns [`Error::NotLeader`]. After [`Error::OutcomeUnknown`], check
    /// the command before retrying. It may still commit.
    pub fn submit(&mut self, command: impl Into<C>) -> Result<Receipt<R>, Error> {
        let data = command.into().encode();
        if data.len() > 65_536 {
            return Err(Error::CommandTooLarge);
        }

        let (reply, answer) = self
            .simulation
            .advance(|group| group.submit(self.peer, &data, self.timeout_ms))?;
        let result = answer.ok_or_else(|| {
            self.simulation.group = None;
            Error::Stopped
        })?;
        Ok(Receipt {
            result,
            position: reply.position,
        })
    }

    /// Ask a fresh majority to confirm leadership and read the current state.
    pub fn read_with_quorum(&mut self) -> Result<&S, Error> {
        self.simulation
            .advance(|group| group.read_with_quorum(self.peer, self.timeout_ms))?;
        Ok(&self.simulation.states[self.peer.number as usize])
    }

    /// Wait for this voter to apply through the receipt. Later commands can
    /// appear too. This read makes no freshness check.
    pub fn read_at_least(&mut self, position: Position) -> Result<&S, Error> {
        self.simulation
            .advance(|group| group.read_at_least(self.peer, position, self.timeout_ms))?;
        Ok(&self.simulation.states[self.peer.number as usize])
    }

    /// Save through the current applied entry. Every voter decodes snapshots
    /// with the same state codec. Include saved results needed for retries.
    pub fn save_snapshot(&mut self) -> Result<(), Error>
    where
        S: Codec,
    {
        let state = self.simulation.states[self.peer.number as usize]
            .clone()
            .encode();
        self.simulation.decode_snapshot = Some(S::decode);
        self.simulation
            .advance(|group| group.save(self.peer, &state))?;
        Ok(())
    }

    /// Cut the power. Only the disk and messages in flight survive.
    pub fn crash(self) -> Result<CrashedVoter, Error> {
        let initial = self.simulation.initial.clone();
        self.simulation.advance(|group| group.crash(self.peer))?;
        self.simulation.states[self.peer.number as usize] = initial;
        Ok(CrashedVoter(self.peer))
    }
}
