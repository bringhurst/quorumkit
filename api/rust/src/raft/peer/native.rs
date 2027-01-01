//! Which bytes can leave a voter? Borrow each application entry from the
//! open handle and copy each packet before the next event. See
//! `quorumkit/raft/peer.h` for the layout and ownership of each field.

mod backup;
mod capture;
mod demand;
mod diagnostics;
mod installations;
mod membership;
mod offer;
mod policy;
mod saves;
mod seed;
mod transfers;
mod write;

pub use backup::{Backup, BackupError, BackupOptions};
pub use capture::{
    SnapshotAdmission, SnapshotGrace, SnapshotLimits, SnapshotPool, SnapshotRate, SnapshotRequest,
    SnapshotSkip, SnapshotTicket,
};
pub use demand::{SnapshotInterest, SnapshotPlace, SnapshotWait};
pub use installations::{
    InstallPublication, InstallStep, Installations, OfferOutcome, SuffixDecision,
};
pub(super) use offer::Hold;
pub use offer::{TransferLimits, TransferPool, TransferUsage};
pub use policy::{LogSize, LogUsage, SnapshotAction, SnapshotCheck, SnapshotPlan, SnapshotPolicy};
pub(super) use saves::Batch;
pub use saves::{SaveResult, SnapshotSave, SnapshotSaves};
pub use seed::{SeedCheck, SeedError, SeedMode, SeedOptions, SeedReceipt, restore_seed};
pub use transfers::SnapshotTransfers;

use super::{CommitPosition, Entry, LogPosition, PeerError, QuorumRead, Request, Ticket};
use crate::bytes::Bytes;
use crate::raft::{NAME_BYTES, VOTER_COUNT};
use std::ffi::{CStr, CString, c_char, c_int, c_void};
use std::path::Path;
use std::ptr::{self, NonNull};
pub(super) use write::Write;

const EMPTY: c_int = 1;
const PENDING: c_int = 11;

fn check(status: c_int) -> Result<(), PeerError> {
    match status {
        0 => Ok(()),
        2 => Err(PeerError::Invalid),
        3 => Err(PeerError::NotLeader),
        6 => Err(PeerError::TransportUnavailable),
        7 => Err(PeerError::Configuration),
        8 => Err(PeerError::Listen),
        9 => Err(PeerError::Busy),
        10 => Err(PeerError::StaleMembership),
        12 => Err(PeerError::OutcomeUnknown),
        13 => Err(PeerError::Cancelled),
        _ => Err(PeerError::Stopped),
    }
}

fn path(directory: &Path) -> Result<CString, PeerError> {
    CString::new(directory.as_os_str().as_encoded_bytes()).map_err(|_| PeerError::Invalid)
}

fn name(value: &str) -> Result<CString, PeerError> {
    if !NAME_BYTES.contains(&value.len()) {
        return Err(PeerError::Invalid);
    }

    CString::new(value).map_err(|_| PeerError::Invalid)
}

fn voter_names(voters: &[impl AsRef<str>]) -> Result<Vec<CString>, PeerError> {
    if !VOTER_COUNT.contains(&voters.len()) {
        return Err(PeerError::Invalid);
    }

    voters.iter().map(|s| name(s.as_ref())).collect()
}

#[repr(C)]
#[derive(Default)]
pub(super) struct View {
    pub term: u64,
    pub committed: u64,
    pub applied: u64,
    pub deadline_ms: u64,
    pub leader_ready: bool,
}

#[repr(C)]
struct Commit {
    group: *const c_char,
    position: LogPosition,
}

// On success the caller must pass a complete position and keep the
// voter's group string live through the copy. Pending leaves it unwritten.
unsafe fn check_commit(
    status: c_int,
    commit: std::mem::MaybeUninit<Commit>,
) -> Result<Option<CommitPosition>, PeerError> {
    if status == PENDING {
        return Ok(None);
    }
    check(status)?;

    // SAFETY: The caller guarantees both fields on success.
    unsafe {
        let commit = commit.assume_init();
        let group = CStr::from_ptr(commit.group)
            .to_str()
            .map_err(|_| PeerError::Stopped)?;
        Ok(Some(CommitPosition {
            group: group.to_owned(),
            position: commit.position,
        }))
    }
}

#[repr(C)]
struct Output {
    kind: c_int,
    bytes: Bytes,
    position: LogPosition,
    destination: *const c_char,
    ticket: Ticket,
}

pub(super) enum Effect<'a> {
    Apply(Entry<'a>),
    Prepare(Entry<'a>, Ticket),
    Restore(LogPosition),
    Send(Request),
}

#[repr(C)]
struct Options {
    group: *const c_char,
    local: *const c_char,
    directory: *const c_char,
    start: c_int,
    voters: membership::Names,
    snapshot_format: *const c_char,
}

pub(super) enum Start<'a> {
    Bootstrap(&'a [&'a str]),
    Learner,
    Reopen,
}

pub(super) enum Edit {
    Add,
    Remove,
}

// NonNull keeps the owner on the opening thread. Only Drop closes it.
pub(super) struct Handle(NonNull<c_void>);

impl Drop for Handle {
    fn drop(&mut self) {
        // SAFETY: A successful open gave us sole ownership of the voter.
        unsafe { quorumkit_raft_peer_close(self.0.as_ptr()) }
    }
}

impl Handle {
    pub fn open(
        group: &str,
        local: &str,
        directory: &Path,
        start: Start<'_>,
        snapshot_format: Option<&str>,
    ) -> Result<Self, PeerError> {
        let group = name(group)?;
        let local = name(local)?;
        let path = path(directory)?;
        let format = snapshot_format.map(name).transpose()?;

        // Match quorumkit_raft_start. Only a new voter can name its initial list.
        let (start, names) = match start {
            Start::Bootstrap(voters) => (1, voter_names(voters)?),
            Start::Learner => (2, Vec::new()),
            Start::Reopen => (3, Vec::new()),
        };
        let pointers: Vec<_> = names.iter().map(|s| s.as_ptr()).collect();
        let options = Options {
            group: group.as_ptr(),
            local: local.as_ptr(),
            directory: path.as_ptr(),
            start,
            voters: if pointers.is_empty() {
                membership::NO_NAMES
            } else {
                membership::Names {
                    names: pointers.as_ptr(),
                    count: pointers.len(),
                }
            },
            snapshot_format: format.as_ref().map_or(ptr::null(), |s| s.as_ptr()),
        };

        let mut handle = ptr::null_mut();
        // SAFETY: All strings and the voter array outlive the call. On
        // success the local output receives one handle for this owner.
        let status = unsafe { quorumkit_raft_peer_open(&options, 0, &mut handle) };

        match check(status) {
            Ok(()) => Ok(Self(NonNull::new(handle).ok_or(PeerError::Open)?)),
            Err(PeerError::Invalid) => Err(PeerError::Invalid),
            Err(_) => Err(PeerError::Open),
        }
    }

    pub fn inspect(&self) -> Result<View, PeerError> {
        let mut view = View::default();

        // SAFETY: The voter is open. The output is a local C view.
        check(unsafe { quorumkit_raft_peer_inspect(self.0.as_ptr(), &mut view) })?;
        Ok(view)
    }

    pub fn leadership(&self) -> Result<(Option<String>, bool), PeerError> {
        let mut leader = ptr::null();
        let mut transferring = false;

        // SAFETY: The outputs are local. The voter owns any returned name
        // until its next event, which needs a mutable borrow of this handle.
        unsafe {
            check(quorumkit_raft_peer_leadership(
                self.0.as_ptr(),
                &mut leader,
                &mut transferring,
            ))?;

            let name = if leader.is_null() {
                None
            } else {
                let name = CStr::from_ptr(leader)
                    .to_str()
                    .map_err(|_| PeerError::Invalid)?;
                Some(name.to_owned())
            };
            Ok((name, transferring))
        }
    }

    pub fn prepared(&mut self, ticket: Ticket) -> Result<(), PeerError> {
        // SAFETY: The handle belongs to this owner. The ticket is a value
        // copied from its last effect. No borrow of the image remains.
        check(unsafe { quorumkit_raft_peer_prepared(self.0.as_ptr(), ticket) })
    }

    pub fn next(&mut self, shared: bool) -> Result<Option<Effect<'_>>, PeerError> {
        let mut output = std::mem::MaybeUninit::uninit();

        // SAFETY: The handle is exclusive and the output fits one effect.
        let status = unsafe { quorumkit_raft_peer_next(self.0.as_ptr(), output.as_mut_ptr()) };
        if status == EMPTY {
            return Ok(None);
        }
        check(status)?;

        // SAFETY: A successful call initialized every field.
        let output = unsafe { output.assume_init() };

        // SAFETY: This handle owns the output bytes. No event or close
        // can run during the borrow of self.
        let data = unsafe { output.bytes.view(&self.0) };
        let entry = Entry {
            position: output.position,
            data,
        };

        match output.kind {
            0 => Ok(Some(Effect::Apply(entry))),
            1 => Ok(Some(Effect::Restore(entry.position))),
            3 => Ok(Some(Effect::Prepare(entry, output.ticket))),
            2 => {
                // SAFETY: SEND names its destination with a C string that
                // stays live through this copy, just like the packet.
                let destination = unsafe { CStr::from_ptr(output.destination) }
                    .to_str()
                    .map_err(|_| PeerError::Stopped)?
                    .to_owned();

                let hold = if shared {
                    self.hold_transfer(output.ticket)?
                } else {
                    None
                };

                Ok(Some(Effect::Send(Request {
                    destination,
                    data: data.to_vec(),
                    ticket: output.ticket,
                    _hold: hold,
                })))
            }
            _ => Err(PeerError::Stopped),
        }
    }

    pub fn connect(&mut self, directory: &Path, timeout: u32) -> Result<(), PeerError> {
        let path = path(directory)?;

        // SAFETY: The exclusive voter borrows the path only for this call.
        check(unsafe { quorumkit_raft_peer_connect(self.0.as_ptr(), path.as_ptr(), timeout) })
    }

    pub fn wait(&mut self, now: u64, wait: u32) -> Result<(), PeerError> {
        // SAFETY: The owner keeps the voter open throughout the wait.
        check(unsafe { quorumkit_raft_peer_wait(self.0.as_ptr(), now, wait) })
    }

    pub fn step(&mut self, now: u64) -> Result<(), PeerError> {
        // SAFETY: The voter owns the packet until this step consumes it.
        check(unsafe { quorumkit_raft_peer_step(self.0.as_ptr(), now) })
    }

    pub fn tick(&mut self, now: u64) -> Result<(), PeerError> {
        // SAFETY: The voter is open and exclusively borrowed.
        check(unsafe { quorumkit_raft_peer_tick(self.0.as_ptr(), now) })
    }

    pub fn propose(
        &mut self,
        now: u64,
        term: u64,
        command: &[u8],
    ) -> Result<LogPosition, PeerError> {
        let mut position = LogPosition { term: 0, index: 0 };

        // SAFETY: The voter, command and output live through submit. The
        // driver copies the command and writes the position on success.
        check(unsafe {
            quorumkit_raft_peer_submit(
                self.0.as_ptr(),
                now,
                term,
                Bytes::borrow(command),
                &mut position,
            )
        })?;
        Ok(position)
    }

    pub fn transfer_to(&mut self, now: u64, term: u64, target: &str) -> Result<(), PeerError> {
        let target = name(target)?;

        // SAFETY: The open peer borrows the target name for this call.
        check(unsafe { quorumkit_raft_peer_transfer(self.0.as_ptr(), now, term, target.as_ptr()) })
    }

    pub fn begin_read(&mut self, now: u64, term: u64) -> Result<QuorumRead, PeerError> {
        let mut read = std::mem::MaybeUninit::uninit();

        // SAFETY: The open voter writes a complete ticket on success.
        unsafe {
            check(quorumkit_raft_peer_begin_read(
                self.0.as_ptr(),
                now,
                term,
                read.as_mut_ptr(),
            ))?;
            Ok(read.assume_init())
        }
    }

    pub fn check_read(&mut self, read: QuorumRead) -> Result<bool, PeerError> {
        // SAFETY: The open voter checks the ticket passed by value.
        let status = unsafe { quorumkit_raft_peer_check_read(self.0.as_ptr(), read) };
        if status == PENDING {
            return Ok(false);
        }

        check(status)?;
        Ok(true)
    }

    pub fn snapshot(&mut self, now: u64, state: &[u8]) -> Result<(), PeerError> {
        const SNAPSHOT_TOO_LARGE: c_int = 14;
        // SAFETY: The exclusive voter borrows the state only for this call.
        let result =
            unsafe { quorumkit_raft_peer_snapshot(self.0.as_ptr(), now, Bytes::borrow(state)) };
        if result == SNAPSHOT_TOO_LARGE {
            return Err(PeerError::SnapshotTooLarge(state.len()));
        }
        check(result)
    }

    pub fn deliver(&mut self, now: u64, sender: &str, packet: &[u8]) -> Result<(), PeerError> {
        let sender = name(sender)?;

        // SAFETY: Both input buffers live through the call. The voter
        // keeps the reply private until the host finishes applying updates.
        check(unsafe {
            quorumkit_raft_peer_deliver(
                self.0.as_ptr(),
                now,
                sender.as_ptr(),
                Bytes::borrow(packet),
            )
        })
    }

    pub fn take_reply(&mut self) -> Result<Vec<u8>, PeerError> {
        let mut reply = Bytes::borrow(&[]);
        // SAFETY: On success the exclusive voter initializes one local view.
        check(unsafe { quorumkit_raft_peer_take_reply(self.0.as_ptr(), &mut reply) })?;

        // SAFETY: This handle owns the reply until the next event or close.
        Ok(unsafe { reply.view(&self.0) }.to_vec())
    }

    pub fn complete(
        &mut self,
        now: u64,
        sender: &str,
        ticket: Ticket,
        reply: &[u8],
    ) -> Result<(), PeerError> {
        let sender = name(sender)?;

        // SAFETY: The sender and reply stay live for this call. The voter
        // checks the ticket, passed by value, against its pending calls.
        check(unsafe {
            quorumkit_raft_peer_complete(
                self.0.as_ptr(),
                now,
                sender.as_ptr(),
                ticket,
                Bytes::borrow(reply),
            )
        })
    }
}

#[link(name = "quorumkit_raft_peer")]
unsafe extern "C" {
    fn quorumkit_raft_peer_open(options: *const Options, now: u64, out: *mut *mut c_void) -> c_int;
    fn quorumkit_raft_peer_close(handle: *mut c_void);
    fn quorumkit_raft_peer_inspect(handle: *mut c_void, view: *mut View) -> c_int;
    fn quorumkit_raft_peer_leadership(
        handle: *mut c_void,
        leader: *mut *const c_char,
        transferring: *mut bool,
    ) -> c_int;
    fn quorumkit_raft_peer_transfer(
        handle: *mut c_void,
        now: u64,
        term: u64,
        target: *const c_char,
    ) -> c_int;
    fn quorumkit_raft_peer_next(handle: *mut c_void, out: *mut Output) -> c_int;
    fn quorumkit_raft_peer_prepared(handle: *mut c_void, ticket: Ticket) -> c_int;
    fn quorumkit_raft_peer_connect(
        handle: *mut c_void,
        directory: *const c_char,
        timeout: u32,
    ) -> c_int;
    fn quorumkit_raft_peer_wait(handle: *mut c_void, now: u64, wait: u32) -> c_int;
    fn quorumkit_raft_peer_step(handle: *mut c_void, now: u64) -> c_int;
    fn quorumkit_raft_peer_tick(handle: *mut c_void, now: u64) -> c_int;
    fn quorumkit_raft_peer_submit(
        handle: *mut c_void,
        now: u64,
        term: u64,
        command: Bytes,
        out: *mut LogPosition,
    ) -> c_int;
    fn quorumkit_raft_peer_begin_read(
        handle: *mut c_void,
        now: u64,
        term: u64,
        read: *mut QuorumRead,
    ) -> c_int;
    fn quorumkit_raft_peer_check_read(handle: *mut c_void, read: QuorumRead) -> c_int;
    fn quorumkit_raft_peer_snapshot(handle: *mut c_void, now: u64, state: Bytes) -> c_int;
    fn quorumkit_raft_peer_deliver(
        handle: *mut c_void,
        now: u64,
        sender: *const c_char,
        packet: Bytes,
    ) -> c_int;
    fn quorumkit_raft_peer_take_reply(handle: *mut c_void, reply: *mut Bytes) -> c_int;
    fn quorumkit_raft_peer_complete(
        handle: *mut c_void,
        now: u64,
        sender: *const c_char,
        ticket: Ticket,
        reply: Bytes,
    ) -> c_int;
}
