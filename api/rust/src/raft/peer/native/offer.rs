//! Can two leaders send a snapshot at once? Share the native pool and
//! keep a slot with the request, even when the transport outlives its voter.

use super::policy::whole_millis;
use super::{EMPTY, Handle, PeerError, Ticket, check};
use std::ffi::{c_int, c_void};
use std::ptr::{self, NonNull};
use std::time::{Duration, Instant};

/// One allowance for outgoing snapshots or incoming stages across voter threads.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct TransferLimits {
    /// Concurrent offers, from 1 through 4096.
    pub jobs: u32,
    /// Total data bytes. Allow one image and each packet copy per job.
    pub memory_bytes: u64,
    /// Include at least the native packet and Rust's copy.
    pub packet_copies: u32,
    /// Give a waiting sender time to wake. Use whole milliseconds.
    pub turn: Duration,
    /// Set only for voters opened at the same instant on one virtual clock.
    pub shared_origin: Option<Instant>,
}

/// One pool sample. The two peaks can come from different transfers.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct TransferUsage {
    /// Active reservations, including packets still owned after a timeout.
    pub jobs: u64,
    /// Data bytes charged for those reservations.
    pub bytes: u64,
    /// Most simultaneous jobs since pool creation.
    pub peak_jobs: u64,
    /// Most bytes charged at once since pool creation.
    pub peak_bytes: u64,
    /// Voters waiting in line for a slot.
    pub waiting: u64,
}

/// Attach this pool once per open before the first snapshot offer.
/// The first attachment chooses the direction. Use separate pools for
/// sending and receiving. Dropping a pool leaves attached voters intact.
pub struct TransferPool {
    handle: NonNull<c_void>,
    origin: Option<Instant>,
}

// SAFETY: The pool has no voter state or owner thread.
unsafe impl Send for TransferPool {}
// SAFETY: Each attachment borrows the pool through the call. Native
// admission serializes changes. No attachment can race drop.
unsafe impl Sync for TransferPool {}

impl TransferPool {
    /// Check that one maximum-size offer can fit the allowance.
    pub fn new(limits: TransferLimits) -> Result<Self, PeerError> {
        let turn = whole_millis(limits.turn)?;
        let options = Limits {
            jobs: limits.jobs,
            memory_bytes: limits.memory_bytes,
            packet_copies: limits.packet_copies,
            turn_ms: u32::try_from(turn).map_err(|_| PeerError::Invalid)?,
            shared_ticks: limits.shared_origin.is_some(),
        };

        let mut pool = ptr::null_mut();
        // SAFETY: C reads the local limits and returns one owned handle on OK.
        check(unsafe { quorumkit_raft_transfer_pool_open(&options, &mut pool) })?;
        Ok(Self {
            handle: NonNull::new(pool).ok_or(PeerError::Invalid)?,
            origin: limits.shared_origin,
        })
    }

    /// Copy the charges without taking a slot. A concurrent change can
    /// leave the sample unavailable. Try again at the next reporting interval.
    pub fn usage(&self) -> Result<Option<TransferUsage>, PeerError> {
        let mut sample = TransferUsage::default();
        // SAFETY: The borrow keeps the pool alive. The native reader
        // writes only to this local value and owns no voter buffers.
        let status =
            unsafe { quorumkit_raft_transfer_pool_read(self.handle.as_ptr(), &mut sample) };
        if status == EMPTY {
            return Ok(None);
        }
        check(status)?;
        Ok(Some(sample))
    }
}

impl Drop for TransferPool {
    fn drop(&mut self) {
        // SAFETY: No borrow remains. Voters have independent references.
        unsafe { quorumkit_raft_transfer_pool_close(self.handle.as_ptr()) }
    }
}

#[derive(Debug)]
pub(in crate::raft::peer) struct Hold(NonNull<c_void>);

// SAFETY: The hold owns a reference to credit alone. The transport
// thread can release it without touching the voter or its store.
unsafe impl Send for Hold {}
// SAFETY: A shared reference has no operations. Only drop enters C.
unsafe impl Sync for Hold {}

impl Drop for Hold {
    fn drop(&mut self) {
        // SAFETY: C issued this unique handle to the request on SEND.
        unsafe { quorumkit_raft_transfer_hold_close(self.0.as_ptr()) }
    }
}

impl Handle {
    pub fn share_transfers(
        &mut self,
        pool: &TransferPool,
        start: Instant,
        incoming: bool,
    ) -> Result<(), PeerError> {
        if pool.origin.is_some_and(|origin| origin != start) {
            return Err(PeerError::Invalid);
        }

        let attach = if incoming {
            quorumkit_raft_peer_share_snapshot_installs
        } else {
            quorumkit_raft_peer_share_snapshot_transfers
        };

        // SAFETY: Both handles live through attachment. The owner thread
        // has exclusive access to the voter and C keeps its own pool copy.
        check(unsafe { attach(self.0.as_ptr(), pool.handle.as_ptr()) })
    }

    pub(super) fn hold_transfer(&self, ticket: Ticket) -> Result<Option<Hold>, PeerError> {
        let mut hold = ptr::null_mut();
        // SAFETY: The last SEND is still current. The lookup consumes no
        // effects and leaves the borrowed packet intact for the copy.
        let status =
            unsafe { quorumkit_raft_peer_hold_transfer(self.0.as_ptr(), ticket, &mut hold) };
        if status == EMPTY {
            return Ok(None);
        }
        check(status)?;
        Ok(Some(Hold(NonNull::new(hold).ok_or(PeerError::Stopped)?)))
    }
}

#[repr(C)]
struct Limits {
    jobs: u32,
    memory_bytes: u64,
    packet_copies: u32,
    turn_ms: u32,
    shared_ticks: bool,
}

unsafe extern "C" {
    fn quorumkit_raft_transfer_pool_open(limits: *const Limits, out: *mut *mut c_void) -> c_int;
    fn quorumkit_raft_transfer_pool_close(pool: *mut c_void);
    fn quorumkit_raft_transfer_pool_read(pool: *const c_void, out: *mut TransferUsage) -> c_int;
    fn quorumkit_raft_peer_share_snapshot_installs(
        voter: *mut c_void,
        pool: *const c_void,
    ) -> c_int;
    fn quorumkit_raft_peer_share_snapshot_transfers(
        voter: *mut c_void,
        pool: *const c_void,
    ) -> c_int;
    fn quorumkit_raft_peer_hold_transfer(
        voter: *const c_void,
        ticket: Ticket,
        out: *mut *mut c_void,
    ) -> c_int;
    fn quorumkit_raft_transfer_hold_close(hold: *mut c_void);
}
