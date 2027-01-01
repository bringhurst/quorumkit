//! When can B answer A? The driver saves the entry before answering.
//! Apply any commands it has learned are committed before releasing
//! the reply to the transport. See Raft, sections 5.3 and 7.

mod native;

pub use native::{
    Backup, BackupError, BackupOptions, InstallPublication, InstallStep, Installations, LogSize,
    LogUsage, OfferOutcome, SaveResult, SeedCheck, SeedError, SeedMode, SeedOptions, SeedReceipt,
    SnapshotAction, SnapshotAdmission, SnapshotCheck, SnapshotGrace, SnapshotInterest,
    SnapshotLimits, SnapshotPlace, SnapshotPlan, SnapshotPolicy, SnapshotPool, SnapshotRate,
    SnapshotRequest, SnapshotSave, SnapshotSaves, SnapshotSkip, SnapshotTicket, SnapshotTransfers,
    SnapshotWait, SuffixDecision, TransferLimits, TransferPool, TransferUsage, restore_seed,
};
use native::{Edit, Effect, Handle, Start};
use std::path::Path;
use std::time::{Duration, Instant};
use std::{fmt, io};

/// Where did the leader append the proposal? Match both fields and the
/// command bytes in [`StateMachine::apply`] before replying.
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
    /// Stable name for the snapshot bytes and retry rules. Set this together
    /// with `snapshot` and `prepare_restore`. None disables snapshot exchanges.
    const SNAPSHOT_FORMAT: Option<&'static str> = None;

    /// Apply one committed command in log order.
    fn apply(&mut self, command: Entry<'_>) -> io::Result<()>;

    /// Encode the state through the last applied entry. Implement this
    /// together with [`Self::prepare_restore`] on every voter that uses snapshots.
    fn snapshot(&self) -> io::Result<Vec<u8>> {
        Err(io::ErrorKind::Unsupported.into())
    }

    /// Decode into a private replacement. The peer installs it only after
    /// publication and log recovery finish. Leave the live state alone.
    fn prepare_restore(&self, _snapshot: Entry<'_>) -> io::Result<Self>
    where
        Self: Sized,
    {
        Err(io::ErrorKind::Unsupported.into())
    }
}

/// Image work on this open, including the last step before a failed callback.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum ImageStep {
    /// No candidate.
    Idle,
    /// Decode a saved image before opening the suffix.
    CheckReopen,
    /// Decode an incoming image before publication.
    CheckInstall,
    /// Activate the image found on disk.
    ActivateReopen,
    /// Activate the published install before replying.
    ActivateInstall,
    /// Could not finish opening the log after validation.
    ReopenFailed,
    /// Could not finish installation after validation.
    InstallFailed,
}

/// Last complete driver view. Each index includes its entry.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct LogProgress {
    /// Published base, if one exists.
    pub snapshot: Option<LogPosition>,
    /// Last known entry, including an uncommitted one.
    pub tip: Option<LogPosition>,
    /// First visible suffix position, even for an empty suffix.
    pub first_index: u64,
    /// Last known commit index.
    pub committed: u64,
    /// Includes no-ops and commands waiting on the application.
    pub applied: u64,
}

/// Local evidence on one open. A failed save can leave the disk ahead.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Diagnostics {
    /// The owner has stopped processing events.
    pub stopped: bool,
    /// An effect or reply was still waiting for the host.
    pub needs_drain: bool,
    /// Which image step was waiting or failed?
    pub image_step: ImageStep,
    /// Absent until recovery finishes opening the log.
    pub log: Option<LogProgress>,
    /// Candidate position for the current step.
    pub image: Option<LogPosition>,
    /// Last image the application activated on this open.
    pub last_restore: Option<LogPosition>,
    /// Last command or image the application finished on this open.
    pub last_update: Option<LogPosition>,
}

/// One observation of local progress. A follower may be behind the leader.
#[derive(Clone, Debug)]
pub struct Status {
    /// Latest term this voter has seen.
    pub term: u64,
    /// Highest index this voter knows is committed.
    pub committed: u64,
    /// Last index the local application has reached.
    pub applied: u64,
    /// A custom transport must call [`Peer::tick`] by this time.
    pub deadline: Instant,
    /// The leader applied its opening entry in this term.
    pub leader_ready: bool,
    /// Last leader seen in the current term. Use this as a routing hint.
    pub known_leader: Option<String>,
    /// A leader handing off the group refuses new proposals.
    pub transferring: bool,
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

/// One call ready to send. The packet can outlive the voter. Keep the
/// request with the transport until it releases the bytes. A pooled
/// snapshot holds a slot through completion and request drop.
#[derive(Debug)]
pub struct Request {
    /// Authenticate this voter before sending the request.
    pub destination: String,
    /// Complete request packet.
    pub data: Vec<u8>,
    /// Pass this to [`Peer::complete`] with the reply or a timeout.
    pub ticket: Ticket,
    // Rust drops fields in declaration order. Free the packet first.
    _hold: Option<native::Hold>,
}

/// One application read. Only the peer that started it can finish it.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(C)]
pub struct QuorumRead {
    instance: u64,
    number: u64,
}

/// One membership read on the peer that issued it.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(C)]
pub struct MembershipRead {
    instance: u64,
    number: u64,
}

/// The applied voter lists and the leader's current target (Raft §6).
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Membership {
    /// Group that answered the read.
    pub group: String,
    /// Term of the leader that answered.
    pub term: u64,
    /// Last entry the application has reached.
    pub applied: u64,
    /// Index of the last applied voter entry or the snapshot base.
    pub configuration_index: u64,
    /// Voters in the new or stable list.
    pub voters: Vec<String>,
    /// A joint configuration also needs a majority of these voters.
    pub old_voters: Vec<String>,
    /// The leader's goal during catch-up or a change.
    pub target: Option<Vec<String>>,
}

impl Membership {
    /// Did the read find one applied list and no change in progress?
    pub fn is_stable(&self) -> bool {
        self.old_voters.is_empty() && self.target.is_none()
    }

    /// Permanently retire a closed store after removing this voter.
    /// Read this view on the leader after removal. Exclude other voter
    /// changes from that read through retirement. Keep the disk for
    /// inspection and never reuse the peer name. A retry is safe.
    pub fn retire(&self, local: &str, directory: impl AsRef<Path>) -> Result<(), PeerError> {
        native::Handle::retire(local, directory.as_ref(), self)
    }
}

/// One admitted change. Stopping the wait leaves Raft running.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(C)]
pub struct VoterChange {
    instance: u64,
    number: u64,
}

/// A committed command, snapshot or voter entry in one group.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct CommitPosition {
    /// Give each new history a fresh group name.
    pub group: String,
    /// Term and index from application, restore or [`Peer::check_change`].
    pub position: LogPosition,
}

/// A command copied for the host queue. Only the issuing voter can start it.
/// Share it with a caller through a scoped borrow or [`std::sync::Arc`].
pub struct Write(native::Write);

/// What the caller knows after cancelling a write.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum WriteOutcome {
    /// The command never entered Raft. A retry is safe.
    Cancelled,
    /// The write may commit. Look up the request ID before retrying.
    Unknown,
    /// The owner already confirmed application.
    Applied,
}

impl Write {
    /// Stop waiting from any thread. The first answer stands.
    #[must_use]
    pub fn cancel(&self) -> WriteOutcome {
        self.0.cancel()
    }
}

/// The result saved when a command applied and the position of that entry.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Applied<R> {
    /// Give this position to another voter for [`Peer::read_at_least`].
    pub commit: CommitPosition,
    /// The application result, even if the state has changed since then.
    pub result: R,
}

/// Local diagnostics for one open of a voter, including after failure.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct ApplicationProgress {
    /// Group this voter belongs to.
    pub group: String,
    /// Last command or snapshot the application finished on this open.
    /// A voter change or no-op skips the application.
    pub last_update: Option<LogPosition>,
}

/// Why did a live voter call fail?
#[derive(Debug)]
pub enum PeerError {
    /// Invalid argument, packet, sender, ticket or time.
    Invalid,
    /// The encoded application state exceeded 64 MiB. The voter can still serve.
    SnapshotTooLarge(usize),
    /// The encoder exceeded the size declared for this reservation.
    CaptureLimit {
        /// Length of the encoded state in bytes.
        bytes: usize,
        /// Maximum state length declared before encoding.
        limit: u64,
    },
    /// Opening the store failed. Inspect the directory before retrying.
    Open,
    /// Check the disk and its owner before retrying retirement.
    Retire,
    /// The SDK was built without TLS support.
    TransportUnavailable,
    /// Check the TLS roster, keys and provider.
    Configuration,
    /// The voter could not bind its local address.
    Listen,
    /// This voter refused the proposal. Find the current leader.
    NotLeader,
    /// Earlier entries or a voter change still need to finish.
    Busy,
    /// Get a fresh membership read and check the approval again.
    StaleMembership,
    /// The write was cancelled before admission. A retry is safe.
    Cancelled,
    /// An admitted request may have committed. Check the saved result or voter list.
    OutcomeUnknown,
    /// The application failed. Check the original error before recovery.
    Application(io::Error),
    /// The voter stopped. A proposal may have committed.
    Stopped,
}

impl fmt::Display for PeerError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Invalid => f.write_str("invalid Raft argument, route or time"),
            Self::SnapshotTooLarge(bytes) => {
                write!(f, "Snapshot state: {bytes} bytes, limit 67108864")
            }
            Self::CaptureLimit { bytes, limit } => {
                write!(f, "Snapshot state: {bytes} bytes, reserved limit {limit}")
            }
            Self::Open => f.write_str("cannot open the Raft voter directory"),
            Self::Retire => f.write_str("cannot retire the Raft voter directory"),
            Self::TransportUnavailable => f.write_str("build with QUORUMKIT_BUILD_TRANSPORT=ON"),
            Self::Configuration => f.write_str("check the TLS roster, keys and provider"),
            Self::Listen => f.write_str("cannot bind the local Raft address"),
            Self::NotLeader => f.write_str("wait for a ready leader"),
            Self::Busy => f.write_str("finish earlier Raft work first"),
            Self::StaleMembership => f.write_str("read membership again"),
            Self::Cancelled => f.write_str("the write was cancelled before admission"),
            Self::OutcomeUnknown => f.write_str("the Raft request may have committed"),
            Self::Application(error) => write!(f, "Raft application: {error}"),
            Self::Stopped => f.write_str("Raft stopped. A write may have committed"),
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
    progress: ApplicationProgress,
    final_view: Option<Diagnostics>,
    final_installs: Option<Installations>,
    final_transfers: Option<SnapshotTransfers>,
    final_save: Option<SnapshotSave>,
    final_batch: Option<native::Batch>,
    requests: Vec<Request>,
    shared_transfers: bool,
}

// An application panic unwinds through this guard. Only a complete drain
// moves the handle back into the peer. Copy the final view before close.
struct Turn<'a, M> {
    peer: &'a mut Peer<M>,
    handle: Option<Handle>,
}

impl<M> Drop for Turn<'_, M> {
    fn drop(&mut self) {
        if let Some(handle) = &mut self.handle {
            self.peer.record_stop(handle);
        }
    }
}

impl<M> Peer<M> {
    fn record_stop(&mut self, handle: &mut Handle) {
        // Drop can run during an application panic. Copy only fixed
        // fields here and allocate the vector when the caller asks.
        // Only packets already handed to the transport can outlive a stop.
        self.requests.clear();
        self.final_installs = handle.installations().ok();
        self.final_transfers = handle.snapshot_transfers().ok();
        self.final_save = handle.latest_save().ok().flatten();
        self.final_batch = handle.take_saves().ok();
        self.final_view = handle.diagnostics().ok().map(|view| Diagnostics {
            stopped: true,
            ..view
        });
    }

    fn stop(&mut self) {
        if let Some(mut handle) = self.handle.take() {
            self.record_stop(&mut handle);
        }
    }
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
        let handle = Handle::open(
            group,
            local,
            directory.as_ref(),
            Start::Bootstrap(voters),
            M::SNAPSHOT_FORMAT,
        )?;
        Self::start(group, handle, state, now)
    }

    /// Open a new learner without a vote. Start serving before promotion.
    /// Use [`Self::reopen`] after a restart, including during catch-up.
    pub fn join_as_learner(
        group: &str,
        local: &str,
        directory: impl AsRef<Path>,
        state: M,
        now: Instant,
    ) -> Result<Self, PeerError> {
        let handle = Handle::open(
            group,
            local,
            directory.as_ref(),
            Start::Learner,
            M::SNAPSHOT_FORMAT,
        )?;
        Self::start(group, handle, state, now)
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
        let handle = Handle::open(
            group,
            local,
            directory.as_ref(),
            Start::Reopen,
            M::SNAPSHOT_FORMAT,
        )?;
        Self::start(group, handle, state, now)
    }

    fn start(group: &str, mut handle: Handle, state: M, start: Instant) -> Result<Self, PeerError> {
        let mut peer = Self {
            handle: None,
            start,
            state,
            progress: ApplicationProgress {
                group: group.to_owned(),
                last_update: None,
            },
            final_view: None,
            final_installs: None,
            final_transfers: None,
            final_save: None,
            final_batch: None,
            requests: Vec::new(),
            shared_transfers: false,
        };

        peer.drain(&mut handle)?;
        peer.handle = Some(handle);
        Ok(peer)
    }

    fn drain(&mut self, handle: &mut Handle) -> Result<(), PeerError> {
        // Record each successful callback before asking for the next
        // update. An error or panic can stop replay in the same batch.
        let mut candidate = None;
        while let Some(effect) = handle.next(self.shared_transfers)? {
            match effect {
                Effect::Apply(entry) => {
                    self.state.apply(entry).map_err(PeerError::Application)?;
                    self.progress.last_update = Some(entry.position);
                }
                Effect::Prepare(image, ticket) => {
                    let next = self
                        .state
                        .prepare_restore(image)
                        .map_err(PeerError::Application)?;
                    // The candidate owns its bytes before the native call releases the image.
                    candidate = Some((image.position, next));
                    handle.prepared(ticket)?;
                }
                Effect::Restore(position) => {
                    let (cut, next) = candidate.take().ok_or(PeerError::Stopped)?;
                    if position != cut {
                        return Err(PeerError::Stopped);
                    }
                    self.state = next;
                    self.progress.last_update = Some(position);
                }
                Effect::Send(request) => self.requests.push(request),
            }
        }

        Ok(())
    }

    fn millis(&self, time: Instant) -> Result<u64, PeerError> {
        let elapsed = time
            .checked_duration_since(self.start)
            .ok_or(PeerError::Invalid)?;
        u64::try_from(elapsed.as_millis()).map_err(|_| PeerError::Invalid)
    }

    fn run<T>(
        &mut self,
        now: Instant,
        call: impl FnOnce(&mut Handle, u64) -> Result<T, PeerError>,
    ) -> Result<T, PeerError> {
        let ms = self.millis(now)?;

        let mut turn = Turn {
            handle: self.handle.take(),
            peer: self,
        };
        let handle = turn.handle.as_mut().ok_or(PeerError::Stopped)?;
        let result = call(handle, ms);
        if matches!(result, Err(PeerError::Stopped)) {
            return result;
        }

        turn.peer.drain(handle)?;
        turn.peer.handle = turn.handle.take();
        result
    }

    fn handle(&self) -> Result<&Handle, PeerError> {
        self.handle.as_ref().ok_or(PeerError::Stopped)
    }

    /// Report the group and last successful update even after a disk or
    /// application failure. Later commands may have committed. Reopen with
    /// a fresh application before reading state again.
    pub fn progress(&self) -> &ApplicationProgress {
        &self.progress
    }

    /// Copy the log and application positions even after a stop. This
    /// cannot acknowledge an update or release a reply.
    pub fn diagnostics(&self) -> Result<Diagnostics, PeerError> {
        match &self.handle {
            Some(handle) => handle.diagnostics(),
            None => self.final_view.ok_or(PeerError::Stopped),
        }
    }

    /// Copy receiver progress, including after the host stopped during a restore.
    pub fn installations(&self) -> Result<Installations, PeerError> {
        match &self.handle {
            Some(handle) => handle.installations(),
            None => self.final_installs.ok_or(PeerError::Stopped),
        }
    }

    /// Copy the sender counters on this open, including after a failed step.
    pub fn snapshot_transfers(&self) -> Result<SnapshotTransfers, PeerError> {
        match &self.handle {
            Some(handle) => handle.snapshot_transfers(),
            None => self.final_transfers.ok_or(PeerError::Stopped),
        }
    }

    /// Copy the last local snapshot attempt even after a stop or a full batch.
    pub fn latest_snapshot_save(&self) -> Result<Option<SnapshotSave>, PeerError> {
        match &self.handle {
            Some(handle) => handle.latest_save(),
            None => Ok(self.final_save),
        }
    }

    /// Take local snapshot saves and their loss count once per batch.
    pub fn take_snapshot_saves(&mut self) -> Result<SnapshotSaves, PeerError> {
        if let Some(handle) = &mut self.handle {
            return handle.take_saves()?.copy();
        }
        match self.final_batch.take() {
            Some(batch) => batch.copy(),
            None => Ok(SnapshotSaves {
                records: Vec::new(),
                dropped: 0,
            }),
        }
    }

    /// Read the local application without a freshness check.
    pub fn state(&self) -> Result<&M, PeerError> {
        self.handle()?;
        Ok(&self.state)
    }

    /// Inspect local progress and the next timer.
    pub fn status(&self) -> Result<Status, PeerError> {
        let handle = self.handle()?;
        let view = handle.inspect()?;
        let (known_leader, transferring) = handle.leadership()?;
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
            known_leader,
            transferring,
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

        self.with_handle(|handle| handle.connect(directory.as_ref(), ms))
    }

    // These calls cannot queue application updates or outgoing packets.
    fn with_handle<T>(
        &mut self,
        call: impl FnOnce(&mut Handle) -> Result<T, PeerError>,
    ) -> Result<T, PeerError> {
        let handle = self.handle.as_mut().ok_or(PeerError::Stopped)?;
        let result = call(handle);
        if matches!(result, Err(PeerError::Stopped)) {
            self.stop();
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
    /// before replying. A proposal may commit after a timeout.
    pub fn propose(
        &mut self,
        now: Instant,
        term: u64,
        command: &[u8],
    ) -> Result<LogPosition, PeerError> {
        self.run(now, |handle, ms| handle.propose(ms, term, command))
    }

    /// Copy up to 64 MiB for the host's queue. One deadline covers queueing
    /// through application. The voter clock rounds down to whole milliseconds
    /// since open. A deadline before open is invalid.
    pub fn queue_write(
        &mut self,
        term: u64,
        command: &[u8],
        deadline: Instant,
    ) -> Result<Write, PeerError> {
        let deadline = self.millis(deadline)?;
        self.with_handle(|handle| handle.queue_write(term, command, deadline))
            .map(Write)
    }

    /// Start once. A caller can stop waiting during the save. The owner
    /// still gets the proposal and applies any committed commands.
    pub fn start_write(&mut self, now: Instant, write: &Write) -> Result<LogPosition, PeerError> {
        self.run(now, |handle, ms| handle.start_write(ms, &write.0))
    }

    /// On `None`, keep driving the voter. Once the command applies, look
    /// up the result saved at that position. The lookup can borrow it from
    /// the state until the next event. A timeout or term change after
    /// admission returns [`PeerError::OutcomeUnknown`].
    pub fn check_write<'a, R>(
        &'a mut self,
        now: Instant,
        write: &Write,
        saved: impl FnOnce(&'a M, LogPosition) -> R,
    ) -> Result<Option<Applied<R>>, PeerError> {
        let ms = self.millis(now)?;
        let commit = self.with_handle(|handle| handle.check_write(ms, &write.0))?;
        Ok(commit.map(|commit| Applied {
            result: saved(&self.state, commit.position),
            commit,
        }))
    }

    /// Ask another voter to campaign after it catches up. Keep driving until
    /// [`Self::status`] names the target in a later term or time runs out.
    /// Stopping the wait leaves the election running.
    pub fn transfer_to(&mut self, now: Instant, term: u64, target: &str) -> Result<(), PeerError> {
        self.run(now, |handle, ms| handle.transfer_to(ms, term, target))
    }

    /// Borrow the local state once it includes this commit. The state may
    /// include later entries too. Keep driving the voter on `None`.
    /// Use a confirmed position. A proposal can still be lost. This read
    /// makes no quorum request.
    pub fn read_at_least(&mut self, commit: &CommitPosition) -> Result<Option<&M>, PeerError> {
        let ready = self.with_handle(|handle| handle.check_applied(commit))?;
        Ok(ready.then_some(&self.state))
    }

    /// Ask for a fresh quorum after the caller requests a read. A successful
    /// start replaces the previous application read and leaves membership
    /// reads alone.
    pub fn begin_read(&mut self, now: Instant, term: u64) -> Result<QuorumRead, PeerError> {
        self.run(now, |handle, ms| handle.begin_read(ms, term))
    }

    /// Keep driving the peer on `None`. Success consumes the ticket and
    /// borrows the applied state so the next event must wait for the reader.
    pub fn check_read(&mut self, read: QuorumRead) -> Result<Option<&M>, PeerError> {
        let ready = self.with_handle(|handle| handle.check_read(read))?;
        Ok(ready.then_some(&self.state))
    }

    /// Ask a quorum who can vote. This replaces the previous membership read.
    pub fn read_membership(
        &mut self,
        now: Instant,
        term: u64,
    ) -> Result<MembershipRead, PeerError> {
        self.run(now, |handle, ms| handle.read_membership(ms, term))
    }

    /// Keep driving the peer on `None`. Rechecking returns the same view.
    pub fn check_membership(
        &mut self,
        read: MembershipRead,
    ) -> Result<Option<Membership>, PeerError> {
        self.with_handle(|handle| handle.check_membership(read))
    }

    /// Catch up the learner and add it through joint consensus (Raft §6).
    /// The leader checks the approval when it reserves the change.
    pub fn add_voter(
        &mut self,
        now: Instant,
        learner: &str,
        expected: &Membership,
    ) -> Result<VoterChange, PeerError> {
        self.run(now, |handle, ms| {
            handle.change(ms, Edit::Add, learner, expected)
        })
    }

    /// Keep driving until [`Self::check_change`] returns the final position.
    pub fn remove_voter(
        &mut self,
        now: Instant,
        voter: &str,
        expected: &Membership,
    ) -> Result<VoterChange, PeerError> {
        self.run(now, |handle, ms| {
            handle.change(ms, Edit::Remove, voter, expected)
        })
    }

    /// Keep driving the peer on `None`. Save the position before the next edit.
    /// After a timeout or [`PeerError::OutcomeUnknown`], read membership on
    /// the current leader before deciding what to do.
    pub fn check_change(
        &mut self,
        change: VoterChange,
    ) -> Result<Option<CommitPosition>, PeerError> {
        self.with_handle(|handle| handle.check_change(change))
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
        self.run(now, |handle, ms| handle.deliver(ms, sender, packet))?;
        self.with_handle(Handle::take_reply)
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

    /// Share snapshot packet space before the first offer on this open.
    /// The pool can serve several voters. Each attaches on its own thread.
    pub fn share_snapshot_transfers(&mut self, pool: &TransferPool) -> Result<(), PeerError> {
        let start = self.start;
        self.with_handle(|handle| handle.share_transfers(pool, start, false))?;
        self.shared_transfers = true;
        Ok(())
    }

    /// Attach a separate incoming stage allowance before the first offer.
    /// Covered retries require no slot. Budget the receive queue and the
    /// application state separately.
    pub fn share_snapshot_installs(&mut self, pool: &TransferPool) -> Result<(), PeerError> {
        let start = self.start;
        self.with_handle(|handle| handle.share_transfers(pool, start, true))
    }

    /// Set the outbound snapshot rate once per open. A 68 MiB burst covers
    /// the largest packet. Every destination and retry shares this credit.
    pub fn pace_snapshot_transfers(&mut self, rate: SnapshotRate) -> Result<(), PeerError> {
        self.with_handle(|handle| handle.pace_snapshot_transfers(rate))
    }

    /// Check the applied prefix without advancing the clock or starting
    /// a writer. Sample again if another event runs before capture.
    pub fn plan_snapshot(
        &mut self,
        now: Instant,
        policy: SnapshotPolicy,
        request: SnapshotCheck,
    ) -> Result<SnapshotPlan, PeerError> {
        let ms = self.millis(now)?;
        let start = self.start;
        self.with_handle(|handle| handle.plan_snapshot(start, ms, policy, request))
    }

    /// Save up to 64 MiB through the last applied entry. An encoding error
    /// leaves the log alone. A failed publication stops the voter.
    pub fn snapshot(&mut self, now: Instant) -> Result<(), PeerError> {
        let bytes = self.state()?.snapshot().map_err(PeerError::Application)?;
        self.run(now, |handle, ms| handle.snapshot(ms, &bytes))
    }
}
