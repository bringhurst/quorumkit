//! Can Bob use the cut that Alice requested? Only a completed save
//! covers a caller. Keep the original minimum on the same open voter.

use super::super::{Peer, StateMachine};
use super::{LogPosition, PeerError, SnapshotPool, check};
use std::ffi::{c_int, c_void};
use std::mem::MaybeUninit;
use std::time::Instant;

/// A caller's minimum on one open voter. Dropping a wait has no effect
/// on other callers or a worker's reservation.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(C)]
pub struct SnapshotWait {
    instance: u64,
    target: u64,
}

impl SnapshotWait {
    /// Inclusive applied index from the original request.
    pub fn target(self) -> u64 {
        self.target
    }

    /// Recheck this target after another event or a worker completion.
    /// A different open returns [`PeerError::Invalid`].
    pub fn check<M: StateMachine>(
        self,
        voter: &mut Peer<M>,
        now: Instant,
    ) -> Result<SnapshotInterest, PeerError> {
        let ms = voter.millis(now)?;
        voter.with_handle(|handle| {
            let mut out = MaybeUninit::<Interest>::uninit();
            // SAFETY: The voter is exclusively borrowed. The wait travels
            // by value. Only OK initializes every output field.
            unsafe {
                let status = quorumkit_raft_peer_check_capture(
                    handle.0.as_ptr(),
                    ms,
                    self,
                    out.as_mut_ptr(),
                );
                if status == 10 {
                    return Err(PeerError::Invalid);
                }
                check(status)?;
                out.assume_init().copy()
            }
        })
    }
}

/// What can this caller do now?
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SnapshotPlace {
    /// Ask again when the voter has applied the requested position.
    Behind,
    /// The published base already covers the request.
    Covered,
    /// Wait for the job at the current prefix.
    Join(SnapshotWait),
    /// An older job still has the writer. The owner remembers this target.
    Defer(SnapshotWait),
    /// Try reserving a new job through the greatest pending minimum.
    Ready(SnapshotWait),
}

/// One owner's answer to a local request. Only a reservation allows encoding.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct SnapshotInterest {
    /// Disposition of this request.
    pub place: SnapshotPlace,
    /// Current durable cut, absent before the first publication.
    pub base: Option<LogPosition>,
    /// Greatest outstanding minimum across all callers on this voter.
    pub wanted: Option<u64>,
}

impl SnapshotPool {
    /// Record a local request without starting a writer. Zero selects the
    /// current applied position. Keep the returned wait for subsequent checks.
    pub fn ask<M: StateMachine>(
        voter: &mut Peer<M>,
        now: Instant,
        minimum: u64,
    ) -> Result<SnapshotInterest, PeerError> {
        let ms = voter.millis(now)?;
        voter.with_handle(|handle| {
            let mut out = MaybeUninit::<Interest>::uninit();
            // SAFETY: The exclusive voter writes the complete answer on OK.
            // No borrowed data survives the call.
            unsafe {
                check(quorumkit_raft_peer_request_capture(
                    handle.0.as_ptr(),
                    ms,
                    minimum,
                    out.as_mut_ptr(),
                ))?;
                out.assume_init().copy()
            }
        })
    }
}

#[repr(C)]
struct Interest {
    place: u8,
    base: LogPosition,
    wanted: u64,
    wait: SnapshotWait,
}

impl Interest {
    fn copy(self) -> Result<SnapshotInterest, PeerError> {
        let place = match self.place {
            1 => SnapshotPlace::Behind,
            2 => SnapshotPlace::Covered,
            3 => SnapshotPlace::Join(self.wait),
            4 => SnapshotPlace::Defer(self.wait),
            5 => SnapshotPlace::Ready(self.wait),
            _ => return Err(PeerError::Stopped),
        };
        Ok(SnapshotInterest {
            place,
            base: (self.base.index != 0).then_some(self.base),
            wanted: (self.wanted != 0).then_some(self.wanted),
        })
    }
}

unsafe extern "C" {
    fn quorumkit_raft_peer_request_capture(
        voter: *mut c_void,
        now: u64,
        minimum: u64,
        out: *mut Interest,
    ) -> c_int;
    fn quorumkit_raft_peer_check_capture(
        voter: *mut c_void,
        now: u64,
        wait: SnapshotWait,
        out: *mut Interest,
    ) -> c_int;
}
