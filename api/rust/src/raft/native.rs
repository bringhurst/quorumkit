//! When can a simulation resume? Borrow the group while the host reads an
//! event. Finish its ticket only after releasing the command or image bytes.

use super::{Error, Position};
use std::ffi::{c_int, c_void};
use std::ptr::{self, NonNull};
use std::slice;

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

#[repr(C)]
pub(super) struct Reply {
    pub peer: Peer,
    pub position: Position,
}

impl Reply {
    fn empty() -> Self {
        Self {
            peer: Peer::default(),
            position: Position {
                group: 0,
                term: 0,
                index: 0,
            },
        }
    }
}

pub(super) struct Call {
    status: c_int,
    reply: Reply,
}

impl Call {
    pub fn pending(&self) -> bool {
        self.status == 6 // QUORUMKIT_RAFT_SIM_NEEDS_APPLY
    }

    pub fn result(self) -> Result<Reply, Error> {
        check(self.status)?;
        Ok(self.reply)
    }
}

// Match quorumkit/raft/simulation.h. Keep unknown enum values out of Rust.
#[repr(C)]
struct Event {
    peer: Peer,
    position: Position,
    ticket: u64,
    kind: c_int,
    submitted: c_int,
    data: *const u8,
    size: usize,
}

pub(super) enum Work<'a> {
    Apply { command: &'a [u8], submitted: bool },
    Validate(&'a [u8]),
    Activate,
}

pub(super) struct Update<'a> {
    pub voter: usize,
    pub ticket: u64,
    pub work: Work<'a>,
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

    pub fn pending(&mut self) -> Result<Update<'_>, Error> {
        let mut event = Event {
            peer: Peer::default(),
            position: Reply::empty().position,
            ticket: 0,
            kind: 0,
            submitted: 0,
            data: ptr::null(),
            size: 0,
        };
        // SAFETY: the group is open and exclusively borrowed. Only a
        // successful call gives us the borrow in event.data.
        check(unsafe { quorumkit_raft_sim_pending(self.0.as_ptr(), &mut event) })?;
        let bytes = if event.size == 0 {
            &[]
        } else {
            // SAFETY: the group owns these bytes until finish or close.
            // The slice borrows self through the last use of the event.
            unsafe { slice::from_raw_parts(event.data, event.size) }
        };
        let work = match event.kind {
            0 => Work::Apply {
                command: bytes,
                submitted: event.submitted != 0,
            },
            1 => Work::Validate(bytes),
            2 => Work::Activate,
            _ => return Err(Error::Stopped),
        };

        Ok(Update {
            voter: event.peer.number as usize,
            ticket: event.ticket,
            work,
        })
    }

    pub fn finish(&mut self, ticket: u64) -> Call {
        let mut reply = Reply::empty();
        // SAFETY: the event borrow ended. Only this group can spend the
        // ticket and the result lives through this call.
        let status = unsafe { quorumkit_raft_sim_finish(self.0.as_ptr(), ticket, &mut reply) };
        Call { status, reply }
    }

    pub fn in_flight(&self) -> Result<u64, Error> {
        let mut packets = 0;
        // SAFETY: the group stays open. The clock only reads the queue.
        check(unsafe { quorumkit_raft_sim_in_flight(self.0.as_ptr(), &mut packets) })?;
        Ok(packets)
    }

    pub fn leader(&mut self, ms: u64) -> Call {
        let mut reply = Reply::empty();
        // SAFETY: self owns the open group. The peer is a local output.
        let status =
            unsafe { quorumkit_raft_sim_wait_for_leader(self.0.as_ptr(), ms, &mut reply.peer) };
        Call { status, reply }
    }

    pub fn voter(&mut self, number: u64) -> Call {
        let mut reply = Reply::empty();
        // SAFETY: self owns the open group. The peer is a local output.
        let status = unsafe { quorumkit_raft_sim_voter(self.0.as_ptr(), number, &mut reply.peer) };
        Call { status, reply }
    }

    pub fn submit(&mut self, peer: Peer, data: &[u8], ms: u64) -> Call {
        let mut reply = Reply::empty();
        // SAFETY: the group, command slice and output live for the call.
        // The simulator copies the command before returning.
        let status = unsafe {
            quorumkit_raft_sim_submit(
                self.0.as_ptr(),
                peer,
                data.as_ptr(),
                data.len(),
                ms,
                &mut reply.position,
            )
        };
        Call { status, reply }
    }

    pub fn read_with_quorum(&mut self, peer: Peer, ms: u64) -> Call {
        // SAFETY: self owns the group. The peer and timeout pass by value.
        let status = unsafe { quorumkit_raft_sim_read_with_quorum(self.0.as_ptr(), peer, ms) };
        Call {
            status,
            reply: Reply::empty(),
        }
    }

    pub fn read_at_least(&mut self, peer: Peer, position: Position, ms: u64) -> Call {
        // SAFETY: self owns the group. The peer and position pass by value.
        let status =
            unsafe { quorumkit_raft_sim_read_at_least(self.0.as_ptr(), peer, position, ms) };
        Call {
            status,
            reply: Reply::empty(),
        }
    }

    pub fn save(&mut self, peer: Peer, state: &[u8]) -> Call {
        // SAFETY: the simulator copies state during this call. It keeps
        // no reference to the host's encoded bytes.
        let status =
            unsafe { quorumkit_raft_sim_save(self.0.as_ptr(), peer, state.as_ptr(), state.len()) };
        Call {
            status,
            reply: Reply::empty(),
        }
    }

    pub fn crash(&mut self, peer: Peer) -> Call {
        // SAFETY: self owns the group. A crash leaves the group open.
        let status = unsafe { quorumkit_raft_sim_crash(self.0.as_ptr(), peer) };
        Call {
            status,
            reply: Reply::empty(),
        }
    }

    pub fn restart(&mut self, crashed: Peer) -> Call {
        let mut reply = Reply::empty();
        // SAFETY: self owns the group. The simulator copies the peer
        // and writes the next generation to the local output on success.
        let status =
            unsafe { quorumkit_raft_sim_restart(self.0.as_ptr(), crashed, &mut reply.peer) };
        Call { status, reply }
    }
}

impl Drop for Group {
    fn drop(&mut self) {
        // SAFETY: open gave us sole ownership. No event can outlive this group.
        unsafe { quorumkit_raft_sim_close(self.0.as_ptr()) }
    }
}

#[link(name = "quorumkit_raft_simulation")]
unsafe extern "C" {
    fn quorumkit_raft_sim_open(voters: u64, seed: u64, out: *mut *mut c_void) -> c_int;
    fn quorumkit_raft_sim_close(group: *mut c_void);
    fn quorumkit_raft_sim_pending(group: *mut c_void, out: *mut Event) -> c_int;
    fn quorumkit_raft_sim_finish(group: *mut c_void, ticket: u64, out: *mut Reply) -> c_int;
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
    fn quorumkit_raft_sim_save(
        group: *mut c_void,
        peer: Peer,
        data: *const u8,
        size: usize,
    ) -> c_int;
    fn quorumkit_raft_sim_crash(group: *mut c_void, peer: Peer) -> c_int;
    fn quorumkit_raft_sim_restart(group: *mut c_void, crashed: Peer, out: *mut Peer) -> c_int;
}
