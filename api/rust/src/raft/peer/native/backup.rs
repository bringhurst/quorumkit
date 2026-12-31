//! Which cut is ready for the archive worker? Reserve on the worker,
//! borrow the voter for one selection and move the job back to the worker.

use super::super::{Peer, StateMachine};
use super::{LogPosition, name, path};
use std::ffi::{c_char, c_int, c_void};
use std::fmt;
use std::path::Path;
use std::ptr::{self, NonNull};

/// One local queue reservation. Keep the group lifetime and worker
/// enrollment outside the voter. Never reuse an earlier job name.
pub struct BackupOptions<'a> {
    /// Private queue directory outside the voter store.
    pub spool: &'a Path,
    /// One enrolled lifetime of this group.
    pub instance: &'a str,
    /// A fresh job name in this queue.
    pub job: &'a str,
    /// Expected Raft group.
    pub group: &'a str,
    /// The same codec name used by the voter.
    pub snapshot_format: &'a str,
    /// Minimum included log index. Zero accepts any published cut.
    pub minimum_index: u64,
    /// Limit on bytes in the local queue.
    pub queue_bytes: u64,
    /// Bytes to leave free for other writes on the volume.
    pub reserve_bytes: u64,
}

/// Which action can the owner take after a local export fails?
#[derive(Debug, Clone, Copy, Eq, PartialEq)]
pub enum BackupError {
    /// The installed SDK has no backup worker.
    Unavailable,
    /// Check arguments, source and job phase.
    Invalid,
    /// The queue has a writer or the voter still has application work.
    Busy,
    /// The largest legal image might exceed a space limit.
    Full,
    /// Inspect the original job before requesting a new copy.
    Exists,
    /// Check the queue before retrying an uncertain publication.
    Io,
    /// Close the voter and inspect its published image.
    Stopped,
}

impl fmt::Display for BackupError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            Self::Unavailable => "build the SDK with QUORUMKIT_BUILD_BACKUP=ON",
            Self::Invalid => "check the backup job, phase, source and limits",
            Self::Busy => "the queue or voter is busy",
            Self::Full => "insufficient backup queue or volume space",
            Self::Exists => "the backup job already exists",
            Self::Io => "inspect the local backup queue",
            Self::Stopped => "the voter could not check its published image",
        })
    }
}

impl std::error::Error for BackupError {}

#[repr(C)]
struct Options {
    spool: *const c_char,
    instance: *const c_char,
    job: *const c_char,
    group: *const c_char,
    format: *const c_char,
    minimum: u64,
    limit: u64,
    reserve: u64,
}

fn check(status: c_int) -> Result<(), BackupError> {
    match status {
        0 => Ok(()),
        1 => Err(BackupError::Unavailable),
        2 => Err(BackupError::Invalid),
        3 => Err(BackupError::Busy),
        4 => Err(BackupError::Full),
        6 => Err(BackupError::Exists),
        8 => Err(BackupError::Stopped),
        _ => Err(BackupError::Io),
    }
}

/// An owned local backup job. Drop it on interruption to release the
/// reservation. A partial job can leave private files for inspection.
pub struct Backup(NonNull<c_void>);

// SAFETY: the job owns its directory lease and its pinned bytes. It has
// no voter or thread-local pointers. All native operations require one
// owner. The exclusive borrow in pin ends before another thread can run.
unsafe impl Send for Backup {}

impl Backup {
    /// Reserve room for the largest legal snapshot before borrowing a voter.
    pub fn reserve(options: BackupOptions<'_>) -> Result<Self, BackupError> {
        let spool = path(options.spool).map_err(|_| BackupError::Invalid)?;
        let field = |s| name(s).map_err(|_| BackupError::Invalid);
        let instance = field(options.instance)?;
        let job = field(options.job)?;
        let group = field(options.group)?;
        let format = field(options.snapshot_format)?;
        let fields = Options {
            spool: spool.as_ptr(),
            instance: instance.as_ptr(),
            job: job.as_ptr(),
            group: group.as_ptr(),
            format: format.as_ptr(),
            minimum: options.minimum_index,
            limit: options.queue_bytes,
            reserve: options.reserve_bytes,
        };

        let mut out = ptr::null_mut();
        // SAFETY: all five strings live through reserve. The native job
        // copies the options and writes one handle only on success.
        check(unsafe { quorumkit_raft_export_reserve(&fields, &mut out) })?;
        Ok(Self(NonNull::new(out).ok_or(BackupError::Io)?))
    }

    /// Select the published image on this voter's thread. Drop the job
    /// on `None`. The source has yet to publish the requested cut.
    pub fn pin<M: StateMachine>(
        &mut self,
        voter: &mut Peer<M>,
    ) -> Result<Option<LogPosition>, BackupError> {
        let peer = voter.handle.as_mut().ok_or(BackupError::Stopped)?;
        let mut cut = LogPosition { term: 0, index: 0 };
        // SAFETY: both handles are exclusively borrowed. The job takes
        // ownership of the image and keeps no pointer to the voter.
        let status = unsafe { quorumkit_raft_peer_pin(peer.0.as_ptr(), self.0.as_ptr(), &mut cut) };
        if status == 5 {
            return Ok(None);
        }
        if status == 8 {
            voter.handle = None;
        }
        check(status)?;
        Ok(Some(cut))
    }

    /// Finish the copy and sync its local ready marker. A remote archive
    /// still needs its own verification and receipt.
    pub fn finish(self) -> Result<(), BackupError> {
        // SAFETY: this call consumes the only owner. Drop closes the job
        // after the native worker returns, including on error.
        check(unsafe { quorumkit_raft_export_finish(self.0.as_ptr()) })
    }
}

impl Drop for Backup {
    fn drop(&mut self) {
        // SAFETY: there is exactly one owner and no call can overlap drop.
        unsafe { quorumkit_raft_export_close(self.0.as_ptr()) }
    }
}

#[link(name = "quorumkit_raft_peer")]
unsafe extern "C" {
    fn quorumkit_raft_export_reserve(options: *const Options, out: *mut *mut c_void) -> c_int;
    fn quorumkit_raft_peer_pin(peer: *mut c_void, job: *mut c_void, cut: *mut LogPosition)
    -> c_int;
    fn quorumkit_raft_export_finish(job: *mut c_void) -> c_int;
    fn quorumkit_raft_export_close(job: *mut c_void);
}
