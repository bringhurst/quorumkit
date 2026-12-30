//! Can the caller keep an approval across another read? Copy the lists
//! while the peer owns the answer. Lend the approved names back to Raft
//! only for the call that reserves the change.

use super::super::{CommitPosition, LogPosition, Membership, MembershipRead, VoterChange};
use super::{Edit, Handle, PENDING, PeerError, check, name, path, voter_names};
use std::ffi::{CStr, c_char, c_int, c_void};
use std::mem::MaybeUninit;
use std::path::Path;

#[repr(C)]
struct Names {
    names: *const *const c_char,
    count: usize,
}

const NO_NAMES: Names = Names {
    names: std::ptr::null(),
    count: 0,
};

#[repr(C)]
struct View {
    group: *const c_char,
    term: u64,
    applied: u64,
    configuration_index: u64,
    voters: Names,
    old_voters: Names,
    target: Names,
}

#[repr(C)]
struct Commit {
    group: *const c_char,
    position: LogPosition,
}

// The caller must hold the peer's borrow of this C string through the copy.
unsafe fn copy_name(value: *const c_char) -> Result<String, PeerError> {
    // SAFETY: The caller passes a live name from the peer.
    unsafe { CStr::from_ptr(value) }
        .to_str()
        .map(str::to_owned)
        .map_err(|_| PeerError::Stopped)
}

// The caller must keep the array and all its names live until this returns.
unsafe fn copy_names(list: &Names) -> Result<Vec<String>, PeerError> {
    let mut names = Vec::new();
    for index in 0..list.count {
        // SAFETY: Each slot in this range points to a live C string.
        names.push(unsafe { copy_name(*list.names.add(index)) }?);
    }

    Ok(names)
}

// Keep the strings and pointer array alive for one native call. A joint
// list or a pending promotion cannot authorize another change or retirement.
fn with_guard<T>(
    expected: &Membership,
    call: impl FnOnce(&View) -> Result<T, PeerError>,
) -> Result<T, PeerError> {
    if !expected.is_stable() {
        return Err(PeerError::StaleMembership);
    }

    let group = name(&expected.group)?;
    let names = voter_names(&expected.voters)?;
    let pointers: Vec<_> = names.iter().map(|s| s.as_ptr()).collect();
    call(&View {
        group: group.as_ptr(),
        term: expected.term,
        applied: expected.applied,
        configuration_index: expected.configuration_index,
        voters: Names {
            names: pointers.as_ptr(),
            count: pointers.len(),
        },
        old_voters: NO_NAMES,
        target: NO_NAMES,
    })
}

impl Handle {
    pub fn retire(local: &str, directory: &Path, current: &Membership) -> Result<(), PeerError> {
        let local = name(local)?;
        let directory = path(directory)?;
        with_guard(current, |guard| {
            // SAFETY: Both strings and the guard live through the call.
            let status =
                unsafe { quorumkit_raft_peer_retire(local.as_ptr(), directory.as_ptr(), guard) };
            match check(status) {
                Err(PeerError::Stopped) => Err(PeerError::Retire),
                result => result,
            }
        })
    }

    pub fn read_membership(&mut self, now: u64, term: u64) -> Result<MembershipRead, PeerError> {
        let mut read = MaybeUninit::uninit();

        // SAFETY: The voter is open. Success writes one read ticket.
        unsafe {
            check(quorumkit_raft_peer_read_membership(
                self.0.as_ptr(),
                now,
                term,
                read.as_mut_ptr(),
            ))?;
            Ok(read.assume_init())
        }
    }

    pub fn check_membership(
        &mut self,
        read: MembershipRead,
    ) -> Result<Option<Membership>, PeerError> {
        let mut view = MaybeUninit::uninit();

        // SAFETY: The peer checks the ticket and writes a view on success.
        let status = unsafe {
            quorumkit_raft_peer_check_membership(self.0.as_ptr(), read, view.as_mut_ptr())
        };
        if status == PENDING {
            return Ok(None);
        }
        check(status)?;

        // SAFETY: Success initialized the view. The exclusive borrow keeps
        // the next read and close from freeing the arrays and their names.
        unsafe {
            let view = view.assume_init();
            Ok(Some(Membership {
                group: copy_name(view.group)?,
                term: view.term,
                applied: view.applied,
                configuration_index: view.configuration_index,
                voters: copy_names(&view.voters)?,
                old_voters: copy_names(&view.old_voters)?,
                target: if view.target.count == 0 {
                    None
                } else {
                    Some(copy_names(&view.target)?)
                },
            }))
        }
    }

    pub fn change(
        &mut self,
        now: u64,
        edit: Edit,
        peer: &str,
        expected: &Membership,
    ) -> Result<VoterChange, PeerError> {
        let apply = match edit {
            Edit::Add => quorumkit_raft_peer_add_voter,
            Edit::Remove => quorumkit_raft_peer_remove_voter,
        };
        with_guard(expected, |guard| {
            let peer = name(peer)?;
            let mut change = MaybeUninit::uninit();

            // SAFETY: The guard and peer name live through the call.
            // A successful admission initializes the ticket.
            unsafe {
                check(apply(
                    self.0.as_ptr(),
                    now,
                    guard,
                    peer.as_ptr(),
                    change.as_mut_ptr(),
                ))?;
                Ok(change.assume_init())
            }
        })
    }

    pub fn check_applied(&self, commit: &CommitPosition) -> Result<bool, PeerError> {
        let group = name(&commit.group)?;
        let position = Commit {
            group: group.as_ptr(),
            position: commit.position,
        };

        // SAFETY: The group name and the voter stay live through the call.
        let status = unsafe { quorumkit_raft_peer_check_applied(self.0.as_ptr(), position) };
        if status == PENDING {
            return Ok(false);
        }

        check(status)?;
        Ok(true)
    }

    pub fn check_change(
        &mut self,
        change: VoterChange,
    ) -> Result<Option<CommitPosition>, PeerError> {
        let mut commit = MaybeUninit::uninit();

        // SAFETY: The peer checks the ticket and writes a position on success.
        let status = unsafe {
            quorumkit_raft_peer_check_change(self.0.as_ptr(), change, commit.as_mut_ptr())
        };
        if status == PENDING {
            return Ok(None);
        }
        check(status)?;

        // SAFETY: Success initialized both fields. The open peer owns the name.
        unsafe {
            let commit = commit.assume_init();
            Ok(Some(CommitPosition {
                group: copy_name(commit.group)?,
                position: commit.position,
            }))
        }
    }
}

unsafe extern "C" {
    fn quorumkit_raft_peer_retire(
        local: *const c_char,
        directory: *const c_char,
        current: *const View,
    ) -> c_int;
    fn quorumkit_raft_peer_read_membership(
        handle: *mut c_void,
        now: u64,
        term: u64,
        read: *mut MembershipRead,
    ) -> c_int;
    fn quorumkit_raft_peer_check_membership(
        handle: *mut c_void,
        read: MembershipRead,
        view: *mut View,
    ) -> c_int;
    fn quorumkit_raft_peer_add_voter(
        handle: *mut c_void,
        now: u64,
        expected: *const View,
        learner: *const c_char,
        change: *mut VoterChange,
    ) -> c_int;
    fn quorumkit_raft_peer_remove_voter(
        handle: *mut c_void,
        now: u64,
        expected: *const View,
        voter: *const c_char,
        change: *mut VoterChange,
    ) -> c_int;
    fn quorumkit_raft_peer_check_applied(handle: *mut c_void, commit: Commit) -> c_int;
    fn quorumkit_raft_peer_check_change(
        handle: *mut c_void,
        change: VoterChange,
        commit: *mut Commit,
    ) -> c_int;
}
