//! Can the new voter reopen the same book? Check two borrowed views and
//! copy the positions before releasing the private import directory.

use super::{Bytes, Commit, CommitPosition, name, path};
use std::ffi::{CStr, c_char, c_int, c_void};
use std::fmt;
use std::mem::MaybeUninit;
use std::path::Path;
use std::ptr::{self, NonNull};

/// A private workspace and the operator's independent recovery ticket.
pub struct SeedOptions<'a> {
    /// Holds the approved decision and the verified local book.
    pub workspace: &'a Path,
    /// Owner named by the approval.
    pub owner: &'a str,
    /// Fencing generation of that owner.
    pub generation: u64,
    /// Digest of the decision from the operator's ticket.
    pub decision: &'a [u8; 64],
    /// New group name.
    pub group: &'a str,
    /// Approved first voter.
    pub local: &'a str,
    /// Same application format as the source.
    pub snapshot_format: &'a str,
    /// Limit on bytes in this directory.
    pub workspace_bytes: u64,
    /// Leave this many bytes free on the volume.
    pub reserve_bytes: u64,
}

/// A new import and a restart have different disk requirements.
#[derive(Debug, Clone, Copy, Eq, PartialEq)]
pub enum SeedMode {
    /// Require an unused seed target.
    Create,
    /// Check the existing import and reuse its voter.
    Resume,
}

/// Decode each image from empty application state.
#[derive(Debug, Clone, Copy, Eq, PartialEq)]
pub enum SeedCheck {
    /// The approved book from the old group.
    Source,
    /// The private seed read through ordinary recovery.
    Reopened,
}

/// The two positions belong to separate histories.
#[derive(Debug, Clone, Eq, PartialEq)]
pub struct SeedReceipt {
    /// Last included position of the approved source.
    pub source: CommitPosition,
    /// The new voter's own first image.
    pub target: CommitPosition,
}

/// Why did the attempt stop?
#[derive(Debug, Clone, Copy, Eq, PartialEq)]
pub enum SeedError {
    /// The native SDK has no backup support.
    Unavailable,
    /// Check the arguments, ticket and application format.
    Invalid,
    /// Another owner holds the workspace.
    Busy,
    /// The private store would exceed its space budget.
    Full,
    /// The application refused a book.
    Application(SeedCheck),
    /// Inspect the decision and store before resuming. Never reset a voter.
    Review,
}

impl fmt::Display for SeedError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            Self::Unavailable => "build the SDK with QUORUMKIT_BUILD_BACKUP=ON",
            Self::Invalid => "invalid seed request",
            Self::Busy => "the recovery workspace has an owner",
            Self::Full => "insufficient space for the seed",
            Self::Application(SeedCheck::Source) => "application refused the source book",
            Self::Application(SeedCheck::Reopened) => "application refused the reopened seed",
            Self::Review => "inspect the recovery decision and seed store",
        })
    }
}

impl std::error::Error for SeedError {}

#[repr(C)]
struct Options {
    workspace: *const c_char,
    owner: *const c_char,
    generation: u64,
    decision: Bytes,
    group: *const c_char,
    local: *const c_char,
    format: *const c_char,
    limit: u64,
    reserve: u64,
}

#[repr(C)]
struct Receipt {
    source: Commit,
    target: Commit,
}

struct Job(NonNull<c_void>);

impl Drop for Job {
    fn drop(&mut self) {
        // SAFETY: the importer owns the only handle. Each callback ends
        // its borrow before close, including when the callback panics.
        unsafe { quorumkit_raft_seed_close(self.0.as_ptr()) }
    }
}

fn check(status: c_int) -> Result<(), SeedError> {
    match status {
        0 => Ok(()),
        1 => Err(SeedError::Unavailable),
        2 => Err(SeedError::Invalid),
        3 => Err(SeedError::Busy),
        4 => Err(SeedError::Full),
        _ => Err(SeedError::Review),
    }
}

/// Start one isolated voter after fencing the old group. Return true from
/// `verify` only after checking the state and saved results. Reopen the
/// published `workspace/seed` as an existing voter. Keep clients and
/// effects off through both promotions, failover and reconciliation.
pub fn restore_seed(
    options: SeedOptions<'_>,
    mode: SeedMode,
    mut verify: impl FnMut(SeedCheck, &[u8]) -> bool,
) -> Result<SeedReceipt, SeedError> {
    let workspace = path(options.workspace).map_err(|_| SeedError::Invalid)?;
    let field = |s| name(s).map_err(|_| SeedError::Invalid);
    let owner = field(options.owner)?;
    let group = field(options.group)?;
    let local = field(options.local)?;
    let format = field(options.snapshot_format)?;
    let request = Options {
        workspace: workspace.as_ptr(),
        owner: owner.as_ptr(),
        generation: options.generation,
        decision: Bytes::borrow(options.decision),
        group: group.as_ptr(),
        local: local.as_ptr(),
        format: format.as_ptr(),
        limit: options.workspace_bytes,
        reserve: options.reserve_bytes,
    };

    let mut out = ptr::null_mut();
    let mut book = MaybeUninit::uninit();
    // SAFETY: all fields live through open. Success writes the handle
    // and a byte view that the handle owns until the next call.
    check(unsafe { quorumkit_raft_seed_open(&request, &mut out, book.as_mut_ptr()) })?;
    let job = Job(NonNull::new(out).ok_or(SeedError::Review)?);
    // SAFETY: open succeeded and the callback cannot keep the slice.
    if !verify(SeedCheck::Source, unsafe {
        book.assume_init().view(&job.0)
    }) {
        return Err(SeedError::Application(SeedCheck::Source));
    }

    let start = match mode {
        SeedMode::Create => 1,
        SeedMode::Resume => 2,
    };
    let mut restored = MaybeUninit::uninit();
    // SAFETY: the source borrow ended. Only this function owns the job.
    check(unsafe { quorumkit_raft_seed_reopen(out, start, restored.as_mut_ptr()) })?;
    // SAFETY: reopen initialized the candidate. Its borrow ends before publish.
    if !verify(SeedCheck::Reopened, unsafe {
        restored.assume_init().view(&job.0)
    }) {
        return Err(SeedError::Application(SeedCheck::Reopened));
    }

    let mut receipt = MaybeUninit::uninit();
    // SAFETY: publish initializes both positions on success. The job
    // keeps both group names alive through the two copies below.
    check(unsafe { quorumkit_raft_seed_publish(out, receipt.as_mut_ptr()) })?;
    // SAFETY: the receipt is initialized and both names are C strings.
    unsafe {
        let receipt = receipt.assume_init();
        let copy = |cut: Commit| -> Result<CommitPosition, SeedError> {
            let group = CStr::from_ptr(cut.group)
                .to_str()
                .map_err(|_| SeedError::Review)?;
            Ok(CommitPosition {
                group: group.to_owned(),
                position: cut.position,
            })
        };
        Ok(SeedReceipt {
            source: copy(receipt.source)?,
            target: copy(receipt.target)?,
        })
    }
}

#[link(name = "quorumkit_raft_peer")]
unsafe extern "C" {
    fn quorumkit_raft_seed_open(
        request: *const Options,
        out: *mut *mut c_void,
        source: *mut Bytes,
    ) -> c_int;
    fn quorumkit_raft_seed_reopen(job: *mut c_void, mode: c_int, restored: *mut Bytes) -> c_int;
    fn quorumkit_raft_seed_publish(job: *mut c_void, receipt: *mut Receipt) -> c_int;
    fn quorumkit_raft_seed_close(job: *mut c_void);
}
