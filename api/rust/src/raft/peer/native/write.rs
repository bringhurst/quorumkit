//! Can Alice hang up while the owner is saving her entry? Only the
//! cancellation decision crosses threads. Keep the voter on its owner.

use super::super::WriteOutcome;
use super::{Bytes, Commit, CommitPosition, Handle, LogPosition, PeerError, check, check_commit};
use std::ffi::{c_int, c_void};
use std::ptr::{self, NonNull};

pub(in crate::raft::peer) struct Write(NonNull<c_void>);

// SAFETY: The write owns its command and can be cancelled or dropped on
// any thread. It holds no reference to the voter or caller's buffer.
unsafe impl Send for Write {}

// SAFETY: Cancel touches only the atomic decision. Start and check require
// the issuing voter. Other voters fail the immutable instance check first.
unsafe impl Sync for Write {}

impl Drop for Write {
    fn drop(&mut self) {
        // SAFETY: Every native call borrows this owner through its return.
        unsafe { quorumkit_raft_write_close(self.0.as_ptr()) }
    }
}

impl Write {
    pub fn cancel(&self) -> WriteOutcome {
        // SAFETY: The shared borrow keeps the write live throughout cancellation.
        match check(unsafe { quorumkit_raft_write_cancel(self.0.as_ptr()) }) {
            Ok(()) => WriteOutcome::Applied,
            Err(PeerError::Cancelled) => WriteOutcome::Cancelled,
            Err(_) => WriteOutcome::Unknown,
        }
    }
}

impl Handle {
    pub fn queue_write(
        &mut self,
        term: u64,
        command: &[u8],
        deadline: u64,
    ) -> Result<Write, PeerError> {
        let mut write = ptr::null_mut();

        // SAFETY: The peer copies the borrowed bytes before returning one
        // owned write through the local output.
        check(unsafe {
            quorumkit_raft_peer_queue_write(
                self.0.as_ptr(),
                term,
                deadline,
                Bytes::borrow(command),
                &mut write,
            )
        })?;
        Ok(Write(NonNull::new(write).ok_or(PeerError::Stopped)?))
    }

    pub fn start_write(&mut self, now: u64, write: &Write) -> Result<LogPosition, PeerError> {
        let mut position = LogPosition { term: 0, index: 0 };

        // SAFETY: Both borrows last through the save. Only the issuing
        // voter can start this write and fill in its proposal.
        check(unsafe {
            quorumkit_raft_peer_start_write(self.0.as_ptr(), now, write.0.as_ptr(), &mut position)
        })?;
        Ok(position)
    }

    pub fn check_write(
        &mut self,
        now: u64,
        write: &Write,
    ) -> Result<Option<CommitPosition>, PeerError> {
        let mut commit = std::mem::MaybeUninit::uninit();

        // SAFETY: Both handles stay live. Success writes the position and
        // the group name owned by this voter through the copy.
        unsafe {
            let status = quorumkit_raft_peer_check_write(
                self.0.as_ptr(),
                now,
                write.0.as_ptr(),
                commit.as_mut_ptr(),
            );
            check_commit(status, commit)
        }
    }
}

unsafe extern "C" {
    fn quorumkit_raft_peer_queue_write(
        handle: *mut c_void,
        term: u64,
        deadline: u64,
        command: Bytes,
        write: *mut *mut c_void,
    ) -> c_int;
    fn quorumkit_raft_peer_start_write(
        handle: *mut c_void,
        now: u64,
        write: *mut c_void,
        position: *mut LogPosition,
    ) -> c_int;
    fn quorumkit_raft_peer_check_write(
        handle: *mut c_void,
        now: u64,
        write: *mut c_void,
        commit: *mut Commit,
    ) -> c_int;
    fn quorumkit_raft_write_cancel(write: *mut c_void) -> c_int;
    fn quorumkit_raft_write_close(write: *mut c_void);
}
