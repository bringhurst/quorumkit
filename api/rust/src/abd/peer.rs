//! Can a packet outlive its sender? Copy the borrowed bytes on release.
//! One native handle owns all buffers until the next event or close.
//! See `quorumkit/abd/register.h`.

use super::{
    Bytes, Completion, Error, Image, Options, Packet, Phase, ReadResult, Request, Status, Step,
    Tag, WriteReceipt, check,
};
use std::ffi::{c_int, c_void};
use std::mem::MaybeUninit;
use std::ptr::{self, NonNull};
use std::sync::Arc;

#[repr(C)]
struct Group {
    name: Bytes,
    peer: u64,
    size: u64,
    writer: u64,
    initial: Bytes,
    encoding: Bytes,
}

#[repr(C)]
struct Disk {
    generation: u64,
    data: Bytes,
}

#[repr(C)]
struct Reply {
    local: Tag,
    phase: c_int,
    pending: u64,
    started: u64,
    result: c_int,
    completed: u64,
    tag: Tag,
    value: Bytes,
    destinations: u64,
    packet: Bytes,
}

unsafe extern "C" {
    fn quorumkit_abd_create(
        group: *const Group,
        handle: *mut *mut c_void,
        save: *mut Disk,
    ) -> c_int;
    fn quorumkit_abd_reopen(
        group: *const Group,
        saved: *const Disk,
        handle: *mut *mut c_void,
        save: *mut Disk,
    ) -> c_int;
    fn quorumkit_abd_begin_read(handle: *mut c_void, save: *mut Disk) -> c_int;
    fn quorumkit_abd_begin_write(handle: *mut c_void, value: Bytes, save: *mut Disk) -> c_int;
    fn quorumkit_abd_receive(
        handle: *mut c_void,
        sender: u64,
        packet: Bytes,
        save: *mut Disk,
    ) -> c_int;
    fn quorumkit_abd_retry(handle: *mut c_void, save: *mut Disk) -> c_int;
    fn quorumkit_abd_release(handle: *mut c_void, step: *mut Reply) -> c_int;
    fn quorumkit_abd_close(handle: *mut c_void);
}

pub(super) enum Event<'a> {
    Read,
    Write(&'a [u8]),
    Receive(u64, &'a [u8]),
    Retry,
}

// NonNull keeps this owner on the opening thread.
pub(super) struct Handle(NonNull<c_void>);

impl Drop for Handle {
    fn drop(&mut self) {
        // SAFETY: Only a successful open creates a handle. It has one owner.
        unsafe { quorumkit_abd_close(self.0.as_ptr()) };
    }
}

impl Handle {
    pub(super) fn open(
        config: Options<'_>,
        peer: u64,
        saved: Option<&Image>,
    ) -> Result<(Self, Option<Image>), Error> {
        let group = Group {
            name: Bytes::borrow(config.name),
            peer,
            size: config.peers,
            writer: config.writers.number(config.peers)?,
            initial: Bytes::value(config.initial)?,
            encoding: Bytes::borrow(config.encoding),
        };
        let mut handle = ptr::null_mut();
        let mut save = MaybeUninit::uninit();

        // SAFETY: The group and optional image borrow live slices for this
        // call. The handle and disk outputs point to separate writable slots.
        let status = unsafe {
            if let Some(image) = saved {
                let disk = Disk {
                    generation: image.generation,
                    data: Bytes::borrow(&image.data),
                };
                quorumkit_abd_reopen(&group, &disk, &mut handle, save.as_mut_ptr())
            } else {
                quorumkit_abd_create(&group, &mut handle, save.as_mut_ptr())
            }
        };
        check(status)?;
        let handle = Self(NonNull::new(handle).ok_or(Error::Unavailable)?);

        // SAFETY: A successful open initialized the save for this handle.
        let image = unsafe { handle.image(save.assume_init()) };
        Ok((handle, image))
    }

    // The disk must be the current save from this handle.
    unsafe fn image(&self, disk: Disk) -> Option<Image> {
        if disk.generation == 0 {
            return None;
        }

        // SAFETY: This handle owns the current save throughout the copy.
        let data = unsafe { disk.data.view(&self.0) }.to_vec();
        Some(Image {
            generation: disk.generation,
            data,
        })
    }

    pub(super) fn stage(&mut self, event: Event<'_>) -> Result<Option<Image>, Error> {
        let handle = self.0.as_ptr();
        let mut save = MaybeUninit::uninit();
        let out = save.as_mut_ptr();

        // SAFETY: The handle is exclusive. Each slice stays live for the
        // call. C borrows its contents and writes one save on success.
        let status = unsafe {
            match event {
                Event::Read => quorumkit_abd_begin_read(handle, out),
                Event::Write(value) => quorumkit_abd_begin_write(handle, Bytes::value(value)?, out),
                Event::Receive(sender, packet) => {
                    quorumkit_abd_receive(handle, sender, Bytes::borrow(packet), out)
                }
                Event::Retry => quorumkit_abd_retry(handle, out),
            }
        };
        check(status)?;

        // SAFETY: The successful event initialized this handle's current save.
        Ok(unsafe { self.image(save.assume_init()) })
    }

    pub(super) fn release(&mut self, owner: u64) -> Result<(Status, Step), Error> {
        let mut reply = MaybeUninit::uninit();

        // SAFETY: We own the handle and pass space for one complete reply.
        check(unsafe { quorumkit_abd_release(self.0.as_ptr(), reply.as_mut_ptr()) })?;

        // SAFETY: Release succeeded. Both byte views belong to this handle
        // and are copied before it accepts another event.
        let reply = unsafe { reply.assume_init() };

        let number = |sequence| (sequence != 0).then_some(Request { owner, sequence });
        let phase = match reply.phase {
            0 => Phase::Idle,
            1 => Phase::Query,
            2 => Phase::Copy,
            other => return Err(Error::UnexpectedStatus(other)),
        };
        let status = Status {
            local: reply.local,
            phase,
            pending: number(reply.pending),
        };

        let request = Request {
            owner,
            sequence: reply.completed,
        };
        let tag = reply.tag;
        let completed = match reply.result {
            0 => None,
            1 => {
                // SAFETY: The reply's read value is live until the next event.
                let value = unsafe { reply.value.view(&self.0) }.to_vec();
                Some(Completion::Read(ReadResult {
                    request,
                    tag,
                    value,
                }))
            }
            2 => Some(Completion::Written(WriteReceipt { request, tag })),
            other => return Err(Error::UnexpectedStatus(other)),
        };

        let mut outgoing = Vec::new();
        let mut mask = reply.destinations;
        if mask != 0 {
            // SAFETY: The packet is part of this handle's current reply.
            let data = Arc::<[u8]>::from(unsafe { reply.packet.view(&self.0) });
            while mask != 0 {
                let to = u64::from(mask.trailing_zeros());
                outgoing.push(Packet {
                    to,
                    data: Arc::clone(&data),
                });
                mask &= mask - 1;
            }
        }

        Ok((
            status,
            Step {
                started: number(reply.started),
                outgoing,
                completed,
            },
        ))
    }
}
