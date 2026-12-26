//! Can Charlie's read overwrite Bo's answer? Borrow the whole group until
//! Bo has copied his bytes. See `quorumkit/abd/simulation.h`.

use super::{Error, Request, Tag, Writers};
use crate::abd::{INCOMPLETE, check};
use std::ffi::{c_int, c_void};
use std::mem::MaybeUninit;
use std::ptr::{self, NonNull};
use std::slice;

#[repr(C)]
struct Bytes {
    data: *const u8,
    size: usize,
}

impl Bytes {
    fn borrow(value: &[u8]) -> Result<Self, Error> {
        if value.len() > 65_536 {
            return Err(Error::ValueTooLarge);
        }

        Ok(Self {
            data: value.as_ptr(),
            size: value.len(),
        })
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) struct Call {
    group: u64,
    pub request: Request,
}

#[repr(C)]
struct Reply {
    kind: c_int,
    tag: Tag,
    value: Bytes,
}

pub(super) struct Answer<'a> {
    pub tag: Tag,
    pub value: Option<&'a [u8]>,
}

// NonNull keeps the group on its opening thread. Only Drop closes it.
pub(super) struct Shop(NonNull<c_void>);

impl Shop {
    pub fn open(peers: u64, seed: u64, writers: Writers, initial: &[u8]) -> Result<Self, Error> {
        let writer = match writers {
            Writers::One(peer) if peer < peers => peer,
            Writers::One(_) => return Err(Error::Invalid),
            Writers::All => u64::MAX,
        };

        let bytes = Bytes::borrow(initial)?;
        let mut handle = ptr::null_mut();

        // SAFETY: C borrows initial until it returns. Only a successful
        // open writes an owned handle to the local pointer.
        check(unsafe { quorumkit_abd_sim_open(peers, writer, bytes, seed, &mut handle) })?;
        Ok(Self(NonNull::new(handle).ok_or(Error::Stopped)?))
    }

    pub fn begin_read(&mut self, peer: u64) -> Result<Call, Error> {
        let mut out = MaybeUninit::uninit();

        // SAFETY: self owns the open group. C fills the local output on OK.
        unsafe {
            check(quorumkit_abd_sim_begin_read(
                self.0.as_ptr(),
                peer,
                out.as_mut_ptr(),
            ))?;
            Ok(out.assume_init())
        }
    }

    pub fn begin_write(&mut self, peer: u64, value: &[u8]) -> Result<Call, Error> {
        let bytes = Bytes::borrow(value)?;
        let mut out = MaybeUninit::uninit();

        // SAFETY: self owns the group. C copies value before returning
        // and fills the separate call number only on success.
        unsafe {
            check(quorumkit_abd_sim_begin_write(
                self.0.as_ptr(),
                peer,
                bytes,
                out.as_mut_ptr(),
            ))?;
            Ok(out.assume_init())
        }
    }

    pub fn wait(&mut self, call: Call, ms: u64) -> Result<Option<Answer<'_>>, Error> {
        let mut out = MaybeUninit::uninit();

        // SAFETY: the group is open and exclusively borrowed. C checks
        // the call number and writes the complete reply only on success.
        let reply = unsafe {
            let status = quorumkit_abd_sim_wait(self.0.as_ptr(), call, ms, out.as_mut_ptr());
            if status == INCOMPLETE {
                return Ok(None);
            }

            check(status)?;
            out.assume_init()
        };

        let value = match reply.kind {
            1 if reply.value.size == 0 => Some(&[][..]),
            1 => {
                // SAFETY: C owns up to 65,536 initialized bytes until the
                // next call. The answer borrows self for that lifetime.
                Some(unsafe { slice::from_raw_parts(reply.value.data, reply.value.size) })
            }
            2 => None,
            _ => return Err(Error::Stopped),
        };

        Ok(Some(Answer {
            tag: reply.tag,
            value,
        }))
    }

    pub fn crash(&mut self, peer: u64) -> Result<(), Error> {
        // SAFETY: self owns the group. The group outlives the crash.
        check(unsafe { quorumkit_abd_sim_crash(self.0.as_ptr(), peer) })
    }

    pub fn restart(&mut self, peer: u64) -> Result<(), Error> {
        // SAFETY: self owns the group. The peer number passes by value.
        check(unsafe { quorumkit_abd_sim_restart(self.0.as_ptr(), peer) })
    }
}

impl Drop for Shop {
    fn drop(&mut self) {
        // SAFETY: open gave us sole ownership. All answers have expired.
        unsafe { quorumkit_abd_sim_close(self.0.as_ptr()) }
    }
}

#[link(name = "quorumkit_abd_simulation")]
unsafe extern "C" {
    fn quorumkit_abd_sim_open(
        peers: u64,
        writer: u64,
        initial: Bytes,
        seed: u64,
        out: *mut *mut c_void,
    ) -> c_int;
    fn quorumkit_abd_sim_close(shop: *mut c_void);
    fn quorumkit_abd_sim_begin_read(shop: *mut c_void, peer: u64, out: *mut Call) -> c_int;
    fn quorumkit_abd_sim_begin_write(
        shop: *mut c_void,
        peer: u64,
        value: Bytes,
        out: *mut Call,
    ) -> c_int;
    fn quorumkit_abd_sim_wait(shop: *mut c_void, call: Call, ms: u64, out: *mut Reply) -> c_int;
    fn quorumkit_abd_sim_crash(shop: *mut c_void, peer: u64) -> c_int;
    fn quorumkit_abd_sim_restart(shop: *mut c_void, peer: u64) -> c_int;
}
