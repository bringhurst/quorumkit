//! How long can a voter borrow the next command? The C simulator owns its
//! bytes until the next call. Borrow the whole group while decoding them.

use super::{Error, Position};
use std::ffi::{c_int, c_void};
use std::ptr::{self, NonNull};
use std::slice;

// Match quorumkit/raft/simulation.h. Keep unknown status codes out of the
// Rust enum. A failed driver can only be closed.
const EMPTY: c_int = 1;

fn check(status: c_int) -> Result<(), Error> {
    match status {
        0 => Ok(()),
        2 => Err(Error::Invalid),
        3 => Err(Error::NotLeader),
        4 => Err(Error::TimedOut),
        5 => Err(Error::OutcomeUnknown),
        _ => Err(Error::Stopped),
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub(super) struct Peer {
    group: u64,
    pub number: u64,
    generation: u64,
}

const NO_POSITION: Position = Position {
    group: 0,
    term: 0,
    index: 0,
};

#[repr(C)]
struct Entry {
    peer: Peer,
    position: Position,
    data: *const u8,
    size: usize,
}

pub(super) struct Applied<'a> {
    pub peer: Peer,
    pub position: Position,
    pub command: &'a [u8],
}

// NonNull keeps this owner on the opening thread. Only Drop can close it.
pub(super) struct Group(NonNull<c_void>);

impl Group {
    pub fn open(voters: u64, seed: u64) -> Result<Self, Error> {
        let mut handle = ptr::null_mut();
        // SAFETY: open writes one new group to the local pointer on success.
        check(unsafe { quorumkit_raft_sim_open(voters, seed, &mut handle) })?;

        Ok(Self(NonNull::new(handle).ok_or(Error::Stopped)?))
    }

    pub fn next(&mut self) -> Result<Option<Applied<'_>>, Error> {
        let mut entry = Entry {
            peer: Peer::default(),
            position: NO_POSITION,
            data: ptr::null(),
            size: 0,
        };

        // SAFETY: the group is open and exclusively borrowed. The output is
        // writable for this call. Only success gives us an entry.
        let status = unsafe { quorumkit_raft_sim_next(self.0.as_ptr(), &mut entry) };
        if status == EMPTY {
            return Ok(None);
        }
        check(status)?;

        let command = if entry.size == 0 {
            &[]
        } else {
            // SAFETY: the group owns these bytes until the next call or
            // close. The returned slice borrows self until its last use.
            unsafe { slice::from_raw_parts(entry.data, entry.size) }
        };

        Ok(Some(Applied {
            peer: entry.peer,
            position: entry.position,
            command,
        }))
    }

    pub fn in_flight(&self) -> Result<u64, Error> {
        let mut packets = 0;
        // SAFETY: the group stays open. The clock only reads the queue.
        check(unsafe { quorumkit_raft_sim_in_flight(self.0.as_ptr(), &mut packets) })?;
        Ok(packets)
    }

    pub fn leader(&mut self, ms: u64) -> Result<Peer, Error> {
        let mut peer = Peer::default();
        // SAFETY: self owns the open group. The peer is a local output.
        check(unsafe { quorumkit_raft_sim_wait_for_leader(self.0.as_ptr(), ms, &mut peer) })?;
        Ok(peer)
    }

    pub fn voter(&mut self, number: u64) -> Result<Peer, Error> {
        let mut peer = Peer::default();
        // SAFETY: self owns the open group. The peer is a local output.
        check(unsafe { quorumkit_raft_sim_voter(self.0.as_ptr(), number, &mut peer) })?;
        Ok(peer)
    }

    pub fn submit(&mut self, peer: Peer, data: &[u8], ms: u64) -> Result<Position, Error> {
        let mut position = NO_POSITION;
        // SAFETY: the group, command slice and output live for the call.
        // The simulator copies the command before returning.
        check(unsafe {
            quorumkit_raft_sim_submit(
                self.0.as_ptr(),
                peer,
                data.as_ptr(),
                data.len(),
                ms,
                &mut position,
            )
        })?;

        Ok(position)
    }

    pub fn read_with_quorum(&mut self, peer: Peer, ms: u64) -> Result<(), Error> {
        // SAFETY: self owns the group. The peer and timeout pass by value.
        check(unsafe { quorumkit_raft_sim_read_with_quorum(self.0.as_ptr(), peer, ms) })
    }

    pub fn read_at_least(&mut self, peer: Peer, position: Position, ms: u64) -> Result<(), Error> {
        // SAFETY: self owns the group. The peer and position pass by value.
        check(unsafe { quorumkit_raft_sim_read_at_least(self.0.as_ptr(), peer, position, ms) })
    }

    pub fn crash(&mut self, peer: Peer) -> Result<(), Error> {
        // SAFETY: self owns the group. A crash leaves the group open.
        check(unsafe { quorumkit_raft_sim_crash(self.0.as_ptr(), peer) })
    }

    pub fn restart(&mut self, crashed: Peer) -> Result<Peer, Error> {
        let mut peer = Peer::default();
        // SAFETY: self owns the group. The simulator checks the old peer
        // and writes the next generation to the local output on success.
        check(unsafe { quorumkit_raft_sim_restart(self.0.as_ptr(), crashed, &mut peer) })?;
        Ok(peer)
    }
}

impl Drop for Group {
    fn drop(&mut self) {
        // SAFETY: open gave us sole ownership. No entry can outlive this group.
        unsafe { quorumkit_raft_sim_close(self.0.as_ptr()) }
    }
}

#[link(name = "quorumkit_raft_simulation")]
unsafe extern "C" {
    fn quorumkit_raft_sim_open(voters: u64, seed: u64, out: *mut *mut c_void) -> c_int;
    fn quorumkit_raft_sim_close(group: *mut c_void);
    fn quorumkit_raft_sim_next(group: *mut c_void, out: *mut Entry) -> c_int;
    fn quorumkit_raft_sim_in_flight(group: *mut c_void, packets: *mut u64) -> c_int;
    fn quorumkit_raft_sim_wait_for_leader(group: *mut c_void, ms: u64, out: *mut Peer) -> c_int;
    fn quorumkit_raft_sim_voter(group: *mut c_void, number: u64, out: *mut Peer) -> c_int;
    fn quorumkit_raft_sim_submit(
        group: *mut c_void,
        peer: Peer,
        data: *const u8,
        size: usize,
        ms: u64,
        out: *mut Position,
    ) -> c_int;
    fn quorumkit_raft_sim_read_with_quorum(group: *mut c_void, peer: Peer, ms: u64) -> c_int;
    fn quorumkit_raft_sim_read_at_least(
        group: *mut c_void,
        peer: Peer,
        position: Position,
        ms: u64,
    ) -> c_int;
    fn quorumkit_raft_sim_crash(group: *mut c_void, peer: Peer) -> c_int;
    fn quorumkit_raft_sim_restart(group: *mut c_void, crashed: Peer, out: *mut Peer) -> c_int;
}
