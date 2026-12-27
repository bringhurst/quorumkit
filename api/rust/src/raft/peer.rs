//! When can B answer A? The driver saves the entry before answering.
//! Apply any commands it has learned are committed before releasing
//! the reply to the transport. See Raft, sections 5.3 and 7.

mod native;

use native::{Effect, Handle};
use std::path::Path;
use std::time::{Duration, Instant};
use std::{fmt, io};

/// Where did the leader append the proposal? Match both fields and the
/// command bytes in [`StateMachine::apply`] before issuing a receipt.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(C)]
pub struct LogPosition {
    /// Term of the leader that appended the entry.
    pub term: u64,
    /// Index in this group's log, including entries without a command.
    pub index: u64,
}

/// A command or snapshot borrowed during an application call.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Entry<'a> {
    /// Position of the command or the last entry in the snapshot.
    pub position: LogPosition,
    /// Bytes in the application's format.
    pub data: &'a [u8],
}

/// One voter's application. Start from the initial state on every open.
/// Replay can run these calls again. Keep external effects out of them.
/// A failed apply or restore stops the voter.
pub trait StateMachine {
    /// Apply one committed command in log order.
    fn apply(&mut self, command: Entry<'_>) -> io::Result<()>;

    /// Encode the state through the last applied entry. Implement this
    /// together with [`Self::restore`] on every voter that uses snapshots.
    fn snapshot(&self) -> io::Result<Vec<u8>> {
        Err(io::ErrorKind::Unsupported.into())
    }

    /// Replace the application state with a complete snapshot.
    fn restore(&mut self, _snapshot: Entry<'_>) -> io::Result<()> {
        Err(io::ErrorKind::Unsupported.into())
    }
}

/// One observation of local progress. A follower may be behind the leader.
#[derive(Clone, Copy, Debug)]
pub struct Status {
    /// Latest term this voter has seen.
    pub term: u64,
    /// Highest index this voter knows is committed.
    pub committed: u64,
    /// Last index the local application has reached.
    pub applied: u64,
    /// A custom transport must call [`Peer::tick`] by this time.
    pub deadline: Instant,
    /// This leader can take proposals in this term.
    pub leader_ready: bool,
}

/// Keep this ticket with the local transport until the call ends. A
/// reopened voter can issue the same number with a different ticket.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(C)]
pub struct Ticket {
    instance: u64,
    number: u64,
}

impl Ticket {
    /// Call number unique to this open voter.
    pub fn number(self) -> u64 {
        self.number
    }
}

/// One call ready to send. The packet can outlive the voter.
#[derive(Debug)]
pub struct Request {
    /// Authenticate this voter before sending the request.
    pub destination: String,
    /// Complete request packet.
    pub data: Vec<u8>,
    /// Pass this to [`Peer::complete`] with the reply or a timeout.
    pub ticket: Ticket,
}

/// Why did a live voter call fail?
#[derive(Debug)]
pub enum PeerError {
    /// Invalid argument, packet, sender, ticket or time.
    Invalid,
    /// Opening the store failed. Inspect the directory before retrying.
    Open,
    /// The SDK was built without TLS support.
    TransportUnavailable,
    /// Check the TLS roster, keys and provider.
    Configuration,
    /// The voter could not bind its local address.
    Listen,
    /// This voter refused the proposal. Find the current leader.
    NotLeader,
    /// The application failed. Check the original error before recovery.
    Application(io::Error),
    /// The voter stopped. A proposal may have committed.
    Stopped,
}

impl fmt::Display for PeerError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Invalid => f.write_str("invalid Raft argument, route or time"),
            Self::Open => f.write_str("cannot open the Raft voter directory"),
            Self::TransportUnavailable => f.write_str("build with QUORUMKIT_BUILD_TRANSPORT=ON"),
            Self::Configuration => f.write_str("check the TLS roster, keys and provider"),
            Self::Listen => f.write_str("cannot bind the local Raft address"),
            Self::NotLeader => f.write_str("wait for a ready leader"),
            Self::Application(error) => write!(f, "Raft application: {error}"),
            Self::Stopped => f.write_str("Raft stopped. An order may have committed"),
        }
    }
}

impl std::error::Error for PeerError {
    fn source(&self) -> Option<&(dyn std::error::Error + 'static)> {
        match self {
            Self::Application(error) => Some(error),
            _ => None,
        }
    }
}

/// A durable Raft voter on its opening thread. Drop it to release the
/// directory and listener. Call [`Peer::connect`] once and [`Peer::step`]
/// in a loop to use TLS. For a custom transport, take requests after
/// opening and after each event. Tick by the next deadline.
///
/// ```compile_fail
/// use quorumkit::raft::{Peer, StateMachine};
/// fn send<M: StateMachine + Send + 'static>(peer: Peer<M>) {
///     std::thread::spawn(move || drop(peer));
/// }
/// ```
pub struct Peer<M> {
    handle: Option<Handle>,
    start: Instant,
    state: M,
    requests: Vec<Request>,
}

impl<M: StateMachine> Peer<M> {
    /// Bootstrap a new private directory once. Include the local voter
    /// in a list of 1 to 512 distinct names. Use 1 to 256 bytes per name.
    pub fn create(
        group: &str,
        local: &str,
        directory: impl AsRef<Path>,
        voters: &[&str],
        state: M,
        now: Instant,
    ) -> Result<Self, PeerError> {
        let handle = Handle::open(group, local, directory.as_ref(), Some(voters))?;
        Self::start(handle, state, now)
    }

    /// Open the saved roster and log. Restore any snapshot and apply
    /// commands as the driver learns they committed. Never reset a voter
    /// to work around failed recovery.
    pub fn reopen(
        group: &str,
        local: &str,
        directory: impl AsRef<Path>,
        state: M,
        now: Instant,
    ) -> Result<Self, PeerError> {
        let handle = Handle::open(group, local, directory.as_ref(), None)?;
        Self::start(handle, state, now)
    }

    fn start(mut handle: Handle, mut state: M, start: Instant) -> Result<Self, PeerError> {
        let mut requests = Vec::new();
        Self::drain(&mut handle, &mut state, &mut requests)?;

        Ok(Self {
            handle: Some(handle),
            start,
            state,
            requests,
        })
    }

    fn drain(
        handle: &mut Handle,
        state: &mut M,
        requests: &mut Vec<Request>,
    ) -> Result<(), PeerError> {
        while let Some(effect) = handle.next()? {
            match effect {
                Effect::Apply(entry) => state.apply(entry).map_err(PeerError::Application)?,
                Effect::Restore(image) => state.restore(image).map_err(PeerError::Application)?,
                Effect::Send(request) => requests.push(request),
            }
        }
        Ok(())
    }

    fn run<T>(
        &mut self,
        now: Instant,
        call: impl FnOnce(&mut Handle, u64) -> Result<T, PeerError>,
    ) -> Result<T, PeerError> {
        let elapsed = now
            .checked_duration_since(self.start)
            .ok_or(PeerError::Invalid)?;
        let ms = u64::try_from(elapsed.as_millis()).map_err(|_| PeerError::Invalid)?;

        // A panic or a failed apply drops the handle here. Never let the
        // caller release a reply or read a half-applied state in that case.
        let mut handle = self.handle.take().ok_or(PeerError::Stopped)?;
        let result = call(&mut handle, ms);
        if matches!(result, Err(PeerError::Stopped)) {
            return result;
        }

        Self::drain(&mut handle, &mut self.state, &mut self.requests)?;
        self.handle = Some(handle);
        result
    }

    fn handle(&self) -> Result<&Handle, PeerError> {
        self.handle.as_ref().ok_or(PeerError::Stopped)
    }

    /// Read the local application without a freshness check.
    pub fn state(&self) -> Result<&M, PeerError> {
        self.handle()?;
        Ok(&self.state)
    }

    /// Inspect local progress and the next timer.
    pub fn status(&self) -> Result<Status, PeerError> {
        let view = self.handle()?.inspect()?;
        let deadline = self
            .start
            .checked_add(Duration::from_millis(view.deadline_ms))
            .ok_or(PeerError::Stopped)?;

        Ok(Status {
            term: view.term,
            committed: view.committed,
            applied: view.applied,
            deadline,
            leader_ready: view.leader_ready,
        })
    }

    /// Open the TLS listener before the first event. Keep the roster and key
    /// separate from the log. Allow 1 to 60000 milliseconds per exchange.
    pub fn connect(
        &mut self,
        directory: impl AsRef<Path>,
        timeout: Duration,
    ) -> Result<(), PeerError> {
        if !(Duration::from_millis(1)..=Duration::from_secs(60)).contains(&timeout) {
            return Err(PeerError::Invalid);
        }

        let ms = u32::try_from(timeout.as_millis()).map_err(|_| PeerError::Invalid)?;

        let handle = self.handle.as_mut().ok_or(PeerError::Stopped)?;
        let result = handle.connect(directory.as_ref(), ms);
        if matches!(result, Err(PeerError::Stopped)) {
            self.handle = None;
        }

        result
    }

    /// Wait for one packet or timer and apply any updates. Pass
    /// [`Duration::ZERO`] to poll. The wait fits in a `u32` in milliseconds.
    pub fn step(&mut self, wait: Duration) -> Result<(), PeerError> {
        let wait = u32::try_from(wait.as_millis()).map_err(|_| PeerError::Invalid)?;
        self.run(Instant::now(), |handle, ms| handle.wait(ms, wait))?;

        self.run(Instant::now(), Handle::step)
    }

    /// Run due timers.
    pub fn tick(&mut self, now: Instant) -> Result<(), PeerError> {
        self.run(now, Handle::tick)
    }

    /// Propose up to 64 MiB in the observed term. Wait for application
    /// before announcing a sale. A proposal may commit after a timeout.
    pub fn propose(
        &mut self,
        now: Instant,
        term: u64,
        command: &[u8],
    ) -> Result<LogPosition, PeerError> {
        self.run(now, |handle, ms| handle.propose(ms, term, command))
    }

    /// Take all requests ready for the host transport.
    pub fn take_requests(&mut self) -> Result<Vec<Request>, PeerError> {
        self.handle()?;
        Ok(std::mem::take(&mut self.requests))
    }

    /// Handle a request and return the reply after application. Take
    /// the sender from the authenticated connection. Packets fit in 68 MiB.
    pub fn receive(
        &mut self,
        now: Instant,
        sender: &str,
        packet: &[u8],
    ) -> Result<Vec<u8>, PeerError> {
        self.run(now, |handle, ms| handle.receive(ms, sender, packet))
    }

    /// Pass the authenticated sender and reply for one outgoing request.
    /// On failure or timeout pass the original destination and `&[]`.
    pub fn complete(
        &mut self,
        now: Instant,
        sender: &str,
        ticket: Ticket,
        reply: &[u8],
    ) -> Result<(), PeerError> {
        self.run(now, |handle, ms| handle.complete(ms, sender, ticket, reply))
    }

    /// Save up to 64 MiB through the last applied entry. An encoding error
    /// leaves the log alone. A failed publication stops the voter.
    pub fn snapshot(&mut self, now: Instant) -> Result<(), PeerError> {
        let bytes = self.state()?.snapshot().map_err(PeerError::Application)?;
        self.run(now, |handle, ms| handle.snapshot(ms, &bytes))
    }
}
