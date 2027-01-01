//! Can a slow encoder still publish the book it froze? Carry one ticket
//! with the private state. Return to the voter to check the cut and save.

use super::super::{Peer, StateMachine};
use super::policy::{Policy, action, whole_millis};
use super::{LogPosition, PeerError, SnapshotAction, SnapshotCheck, SnapshotPolicy, check};
use crate::bytes::Bytes;
use std::ffi::{c_int, c_void};
use std::mem::MaybeUninit;
use std::ptr::{self, NonNull};
use std::time::{Duration, Instant};

/// Pacing for a staging pool or one voter's outbound snapshot requests.
/// The writer and sender have separate credit. Cancellation gives no refund.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct SnapshotRate {
    /// Refill per second on the shared pool clock.
    pub bytes_per_second: u64,
    /// Maximum credit. Must cover a whole stage or the largest legal packet.
    pub burst_bytes: u64,
}

/// Allowance for all participating voters on one volume in this process.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct SnapshotLimits {
    /// Number of simultaneous captures, from 1 through 4096.
    pub jobs: u32,
    /// Total host and native memory in bytes.
    pub memory_bytes: u64,
    /// Space for private stages in bytes.
    pub staging_bytes: u64,
    /// Leave this many bytes for required writes and recovery.
    pub reserve_bytes: u64,
    /// Omit to disable rate checks.
    pub pace: Option<SnapshotRate>,
}

/// Leave the current suffix available while a follower replays it.
/// Reaching either positive limit ends the delay.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct SnapshotGrace {
    /// Time from the first deferral above this base, in whole milliseconds.
    pub max_delay: Duration,
    /// Total encoded bytes above this base, including entries waiting to apply.
    pub max_log_bytes: u64,
}

/// Before freezing the application, declare the most the encoder can use.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct SnapshotRequest {
    /// Applied log thresholds.
    pub policy: SnapshotPolicy,
    /// Event prompting this check.
    pub check: SnapshotCheck,
    /// Enforce this limit on encoded state during encoding.
    pub max_state_bytes: u64,
    /// Include frozen state, encoded bytes and scratch buffers. The native
    /// writer charges its image records separately.
    pub host_bytes: u64,
    /// Expected growth of other files during the capture.
    pub growth_bytes: u64,
    /// Allocation unit for rounding up a staged image on this volume.
    pub block_bytes: u64,
    /// Inclusive minimum index. Zero asks for a new cut.
    pub minimum: u64,
    /// Publish before this instant. The voter rounds down to milliseconds.
    pub deadline: Instant,
    /// Volume allowance before this pool's reservations. Omit if unknown.
    pub free_bytes: Option<u64>,
    /// Omit to capture immediately when the count or byte threshold fires.
    pub grace: Option<SnapshotGrace>,
}

/// Why did the voter leave the encoder idle?
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SnapshotSkip {
    /// Current published index, absent if there has never been a cut.
    Unchanged(Option<u64>),
    /// No trigger fired. Check again at the next age deadline, if any.
    Wait(Option<Instant>),
    /// No log byte count. An age check may still be due later.
    MissingBytes(Option<Instant>),
    /// The request expired before admission.
    Expired,
    /// Another voter was checking the shared pool.
    Contended,
    /// A capture or application update is in progress on this voter.
    Running,
    /// No worker slot is free.
    Full,
    /// Other jobs still own the required memory.
    Memory,
    /// Other jobs still own the required staging space.
    Staging,
    /// No volume reading.
    UnknownSpace,
    /// This job could leave too little space for required writes.
    Reserve,
    /// Check again when the pool can pay for another stage.
    Paced(Instant),
    /// The next deadline would overflow the clock.
    ClockLimit,
    /// The voter has yet to apply through the requested minimum.
    Behind,
    /// A private stage ran out of space. Check the volume again at this time.
    Backoff(Instant),
    /// Retry on new log work, a follower reply or this deadline.
    Replay(Instant),
}

/// Only a ticket allows the host to freeze and encode an image.
pub enum SnapshotAdmission {
    /// No resource reservation was made.
    Skipped(SnapshotSkip),
    /// Keep this ticket through the last use of the encoder buffers.
    Reserved(SnapshotTicket),
}

/// Share this pool across voter threads. Closing it leaves issued tickets
/// valid. Account for other processes using the volume separately.
pub struct SnapshotPool {
    handle: NonNull<c_void>,
    start: Instant,
}

// SAFETY: The pool owns its slots and has no thread-local voter state.
unsafe impl Send for SnapshotPool {}
// SAFETY: The native selector serializes reservations across voters. Each
// call borrows the pool through return, so drop cannot run concurrently.
unsafe impl Sync for SnapshotPool {}

impl SnapshotPool {
    /// Start the pacing clock at `start`. Every sample must be at or after it.
    pub fn new(start: Instant, limits: SnapshotLimits) -> Result<Self, PeerError> {
        let (rate, burst) = match limits.pace {
            Some(pace) if pace.bytes_per_second > 0 && pace.burst_bytes > 0 => {
                (pace.bytes_per_second, pace.burst_bytes)
            }
            Some(_) => return Err(PeerError::Invalid),
            None => (0, 0),
        };
        let options = Limits {
            jobs: limits.jobs,
            memory: limits.memory_bytes,
            staging: limits.staging_bytes,
            reserve: limits.reserve_bytes,
            rate,
            burst,
        };

        let mut out = ptr::null_mut();
        // SAFETY: C copies the local options and writes one owned handle on success.
        check(unsafe { quorumkit_raft_capture_pool_open(&options, &mut out) })?;
        Ok(Self {
            handle: NonNull::new(out).ok_or(PeerError::Invalid)?,
            start,
        })
    }

    /// Check the voter between events. Freeze the selected state on its
    /// thread before letting it handle another event. The returned ticket
    /// owns no reference to the voter or to the live application.
    pub fn reserve<M: StateMachine>(
        &self,
        voter: &mut Peer<M>,
        now: Instant,
        request: SnapshotRequest,
    ) -> Result<SnapshotAdmission, PeerError> {
        // The voter starts at open. A neighbor can open later or restart
        // at zero. Charge both from the pool's original instant.
        let elapsed = now
            .checked_duration_since(self.start)
            .ok_or(PeerError::Invalid)?;
        let ms = voter.millis(now)?;
        let start = voter.start;
        let grace = match request.grace {
            Some(limit) => Grace {
                delay_ms: whole_millis(limit.max_delay)?,
                bytes: limit.max_log_bytes,
            },
            None => Grace::default(),
        };
        let fields = Request {
            policy: request.policy.try_into()?,
            check: request.check as u8,
            limit: request.max_state_bytes,
            host: request.host_bytes,
            growth: request.growth_bytes,
            block: request.block_bytes,
            minimum: request.minimum,
            deadline: voter.millis(request.deadline)?,
            has_free: request.free_bytes.is_some(),
            free: request.free_bytes.unwrap_or(0),
            has_pool_ms: true,
            pool_ms: elapsed
                .as_millis()
                .try_into()
                .map_err(|_| PeerError::Invalid)?,
            has_grace: request.grace.is_some(),
            grace,
        };

        voter.with_handle(|handle| {
            let mut out = MaybeUninit::<Admission>::uninit();
            // SAFETY: Both handles and all fields live through this call.
            // Only success initializes the admission and transfers a ticket.
            let offer = unsafe {
                check(quorumkit_raft_peer_reserve_capture(
                    handle.0.as_ptr(),
                    self.handle.as_ptr(),
                    ms,
                    &fields,
                    out.as_mut_ptr(),
                ))?;
                out.assume_init()
            };
            offer.into_job(start, self.start, fields.limit)
        })
    }
}

impl Drop for SnapshotPool {
    fn drop(&mut self) {
        // SAFETY: Drop has the last borrow. Each ticket keeps its own credit.
        unsafe { quorumkit_raft_capture_pool_close(self.handle.as_ptr()) }
    }
}

/// A single publication right and its reservation. Move it with the
/// private copy. Release all encoder buffers before dropping the ticket.
pub struct SnapshotTicket {
    handle: NonNull<c_void>,
    index: u64,
    trigger: SnapshotAction,
    limit: u64,
    spent: bool,
}

// SAFETY: The ticket owns its reservation. Only a mutable borrow of the
// original open voter can publish it. Drop can release it on any thread.
unsafe impl Send for SnapshotTicket {}

impl SnapshotTicket {
    /// Inclusive applied index selected at admission.
    pub fn index(&self) -> u64 {
        self.index
    }

    /// Which threshold or request triggered the capture?
    pub fn trigger(&self) -> SnapshotAction {
        self.trigger
    }

    /// Publish once after checking the complete candidate. `None` means
    /// expiry, an intervening cut, a newer prefix or a different open.
    /// On [`PeerError::Busy`] after an unchanged save, drop the buffers
    /// and ticket, then reserve again for the retry time.
    pub fn publish<M: StateMachine>(
        &mut self,
        voter: &mut Peer<M>,
        now: Instant,
        state: &[u8],
    ) -> Result<Option<LogPosition>, PeerError> {
        if self.spent {
            return Err(PeerError::Invalid);
        }
        self.spent = true;
        voter.run(now, |handle, ms| {
            let mut cut = LogPosition { term: 0, index: 0 };
            // SAFETY: Both handles are exclusively borrowed. C finishes
            // reading the slice before return and writes cut only on OK.
            let status = unsafe {
                quorumkit_raft_peer_publish_capture(
                    handle.0.as_ptr(),
                    ms,
                    self.handle.as_ptr(),
                    Bytes::borrow(state),
                    &mut cut,
                )
            };
            match status {
                10 => Ok(None),
                14 => Err(PeerError::CaptureLimit {
                    bytes: state.len(),
                    limit: self.limit,
                }),
                _ => check(status).map(|()| Some(cut)),
            }
        })
    }
}

impl Drop for SnapshotTicket {
    fn drop(&mut self) {
        // SAFETY: The owner drops this ticket once, after the last borrow.
        unsafe { quorumkit_raft_capture_ticket_close(self.handle.as_ptr()) }
    }
}

#[repr(C)]
struct Limits {
    jobs: u32,
    memory: u64,
    staging: u64,
    reserve: u64,
    rate: u64,
    burst: u64,
}

#[repr(C)]
#[derive(Default)]
struct Grace {
    delay_ms: u64,
    bytes: u64,
}

#[repr(C)]
struct Request {
    policy: Policy,
    check: u8,
    limit: u64,
    host: u64,
    growth: u64,
    block: u64,
    minimum: u64,
    deadline: u64,
    has_free: bool,
    free: u64,
    has_pool_ms: bool,
    pool_ms: u64,
    has_grace: bool,
    grace: Grace,
}

#[repr(C)]
struct Admission {
    outcome: u8,
    trigger: u8,
    index: u64,
    retry_ms: u64,
    ticket: *mut c_void,
}

impl Admission {
    fn into_job(
        self,
        voter: Instant,
        pool: Instant,
        limit: u64,
    ) -> Result<SnapshotAdmission, PeerError> {
        use SnapshotSkip::*;
        if let Some(handle) = NonNull::new(self.ticket) {
            // Own the ticket before decoding tags so an invalid tag
            // cannot leak the last slot in the pool.
            let mut job = SnapshotTicket {
                handle,
                index: self.index,
                trigger: SnapshotAction::Unchanged,
                limit,
                spent: false,
            };
            if self.outcome != 1 {
                return Err(PeerError::Stopped);
            }
            job.trigger = action(self.trigger)?;
            return Ok(SnapshotAdmission::Reserved(job));
        }

        let deadline = |start: Instant| {
            start
                .checked_add(Duration::from_millis(self.retry_ms))
                .ok_or(PeerError::Invalid)
        };
        let age = || (self.retry_ms != 0).then(|| deadline(voter)).transpose();
        let reason = match self.outcome {
            2 => Unchanged((self.index != 0).then_some(self.index)),
            3 => Wait(age()?),
            4 => MissingBytes(age()?),
            5 => Expired,
            6 => Contended,
            7 => Running,
            8 => Full,
            9 => Memory,
            10 => Staging,
            11 => UnknownSpace,
            12 => Reserve,
            13 => Paced(deadline(pool)?),
            14 => ClockLimit,
            15 => Behind,
            16 => Backoff(deadline(voter)?),
            17 => Replay(deadline(voter)?),
            _ => return Err(PeerError::Stopped),
        };
        Ok(SnapshotAdmission::Skipped(reason))
    }
}

unsafe extern "C" {
    fn quorumkit_raft_capture_pool_open(options: *const Limits, out: *mut *mut c_void) -> c_int;
    fn quorumkit_raft_capture_pool_close(pool: *mut c_void);
    fn quorumkit_raft_peer_reserve_capture(
        voter: *mut c_void,
        pool: *mut c_void,
        now: u64,
        request: *const Request,
        out: *mut Admission,
    ) -> c_int;
    fn quorumkit_raft_peer_publish_capture(
        voter: *mut c_void,
        now: u64,
        ticket: *mut c_void,
        state: Bytes,
        cut: *mut LogPosition,
    ) -> c_int;
    fn quorumkit_raft_capture_ticket_close(ticket: *mut c_void);
}
