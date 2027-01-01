//! Which Raft position reached the application? Copy the fixed fields
//! before a failed event drops the handle, including during a panic.

use super::{Handle, check};
use crate::raft::{Diagnostics, ImageStep, LogPosition, LogProgress, PeerError};
use std::ffi::{c_int, c_void};
use std::mem::MaybeUninit;

#[repr(C)]
struct Log {
    snapshot: LogPosition,
    tip: LogPosition,
    first_index: u64,
    committed: u64,
    applied: u64,
}

#[repr(C)]
struct View {
    stopped: bool,
    needs_drain: bool,
    has_log: bool,
    image_step: u8,
    log: Log,
    image: LogPosition,
    last_restore: LogPosition,
    last_update: LogPosition,
}

unsafe extern "C" {
    fn quorumkit_raft_peer_diagnostics(peer: *const c_void, out: *mut View) -> c_int;
}

fn position(value: LogPosition) -> Option<LogPosition> {
    (value.index != 0).then_some(value)
}

impl Handle {
    pub fn diagnostics(&self) -> Result<Diagnostics, PeerError> {
        let mut view = MaybeUninit::<View>::uninit();
        // SAFETY: The owner still holds the voter. Success initializes
        // every field, including the empty log during a reopen.
        let view = unsafe {
            check(quorumkit_raft_peer_diagnostics(
                self.0.as_ptr(),
                view.as_mut_ptr(),
            ))?;
            view.assume_init()
        };

        let image_step = match view.image_step {
            0 => ImageStep::Idle,
            1 => ImageStep::CheckReopen,
            2 => ImageStep::CheckInstall,
            3 => ImageStep::ActivateReopen,
            4 => ImageStep::ActivateInstall,
            5 => ImageStep::ReopenFailed,
            6 => ImageStep::InstallFailed,
            _ => return Err(PeerError::Stopped),
        };
        let log = view.has_log.then(|| LogProgress {
            snapshot: position(view.log.snapshot),
            tip: position(view.log.tip),
            first_index: view.log.first_index,
            committed: view.log.committed,
            applied: view.log.applied,
        });

        Ok(Diagnostics {
            stopped: view.stopped,
            needs_drain: view.needs_drain,
            image_step,
            log,
            image: position(view.image),
            last_restore: position(view.last_restore),
            last_update: position(view.last_update),
        })
    }
}
