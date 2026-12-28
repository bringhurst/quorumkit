//! How long can A read B's reply? B can close as soon as it hands the
//! packet to the host. Copy all views from `quorumkit/swim.h` here.
//! A failed call leaves the native frame and its pointers intact.

use super::{
    Error, Health, Observation, Outcome, Packet, Report, Settings, Step, Timer, TimerKind, View,
};
use std::ffi::{c_int, c_void};
use std::mem::MaybeUninit;
use std::ptr::{self, NonNull};
use std::slice;

const MAX_PEERS: usize = 512;
const MAX_HELPERS: usize = 16;
const MAX_PACKET: usize = 1143;

#[repr(C)]
struct Options {
    node: u64,
    boot: u64,
    wait: u64,
    period: u64,
    grace: u64,
    copies: u64,
    room: u64,
}

// Read all C enum fields as integers. Check each tag before constructing
// a Rust enum, including the state inside a changed row.
#[repr(C)]
struct RawReport {
    subject: u64,
    incarnation: u64,
    state: c_int,
}

impl From<Report> for RawReport {
    fn from(report: Report) -> Self {
        Self {
            subject: report.subject,
            incarnation: report.incarnation,
            state: match report.state {
                Health::Alive => 0,
                Health::Suspect => 1,
                Health::Dead => 2,
                Health::Left => 3,
            },
        }
    }
}

#[repr(C)]
struct RawView {
    observer: u64,
    report: RawReport,
    observed_at: u64,
}

impl RawView {
    fn copy(&self) -> Result<View, Error> {
        let state = match self.report.state {
            0 => Health::Alive,
            1 => Health::Suspect,
            2 => Health::Dead,
            3 => Health::Left,
            _ => return Err(Error::Unavailable),
        };

        Ok(View {
            observer: self.observer,
            report: Report {
                subject: self.report.subject,
                incarnation: self.report.incarnation,
                state,
            },
            observed_at: self.observed_at,
        })
    }
}

#[repr(C)]
struct RawPacket {
    to: u64,
    data: *const u8,
    size: usize,
}

#[repr(C)]
struct RawTimer {
    kind: c_int,
    observer: u64,
    subject: u64,
    boot: u64,
    sequence: u64,
    incarnation: u64,
    due: u64,
}

impl From<Timer> for RawTimer {
    fn from(timer: Timer) -> Self {
        Self {
            kind: match timer.kind {
                TimerKind::Ask => 0,
                TimerKind::Deadline => 1,
                TimerKind::Expire => 2,
            },
            observer: timer.observer,
            subject: timer.subject,
            boot: timer.boot,
            sequence: timer.sequence,
            incarnation: timer.incarnation,
            due: timer.due,
        }
    }
}

impl RawTimer {
    fn copy(&self) -> Result<Timer, Error> {
        let kind = match self.kind {
            0 => TimerKind::Ask,
            1 => TimerKind::Deadline,
            2 => TimerKind::Expire,
            _ => return Err(Error::Unavailable),
        };

        Ok(Timer {
            kind,
            observer: self.observer,
            subject: self.subject,
            boot: self.boot,
            sequence: self.sequence,
            incarnation: self.incarnation,
            due: self.due,
        })
    }
}

#[repr(C)]
struct RawResult {
    outcome: c_int,
    observer: u64,
    subject: u64,
    boot: u64,
    sequence: u64,
    incarnation: u64,
    started: u64,
    deadline: u64,
    observed_at: u64,
    via: u64,
}

impl RawResult {
    fn copy(&self) -> Result<Observation, Error> {
        let outcome = match self.outcome {
            0 => Outcome::Missed,
            1 => Outcome::Direct,
            2 => Outcome::Relayed(self.via),
            _ => return Err(Error::Unavailable),
        };

        Ok(Observation {
            outcome,
            observer: self.observer,
            subject: self.subject,
            boot: self.boot,
            sequence: self.sequence,
            incarnation: self.incarnation,
            started: self.started,
            deadline: self.deadline,
            observed_at: self.observed_at,
        })
    }
}

#[repr(C)]
struct Frame {
    incarnation: u64,
    packets: *const RawPacket,
    packet_count: usize,
    timers: *const RawTimer,
    timer_count: usize,
    changes: *const RawView,
    change_count: usize,
    result: *const RawResult,
}

#[link(name = "quorumkit_native")]
unsafe extern "C" {
    fn quorumkit_swim_open(
        options: *const Options,
        now: u64,
        others: *const RawReport,
        count: usize,
        handle: *mut *mut c_void,
        step: *mut Frame,
    ) -> c_int;
    fn quorumkit_swim_probe(
        handle: *mut c_void,
        now: u64,
        subject: u64,
        helpers: *const u64,
        count: usize,
        step: *mut Frame,
    ) -> c_int;
    fn quorumkit_swim_receive(
        handle: *mut c_void,
        now: u64,
        sender: u64,
        data: *const u8,
        size: usize,
        step: *mut Frame,
    ) -> c_int;
    fn quorumkit_swim_timeout(
        handle: *mut c_void,
        now: u64,
        timer: *const RawTimer,
        step: *mut Frame,
    ) -> c_int;
    fn quorumkit_swim_notice(
        handle: *mut c_void,
        now: u64,
        report: *const RawReport,
        step: *mut Frame,
    ) -> c_int;
    fn quorumkit_swim_close(handle: *mut c_void) -> c_int;
}

fn check(status: c_int) -> Result<(), Error> {
    match status {
        0 => Ok(()),
        1 => Err(Error::Invalid),
        2 => Err(Error::Exhausted),
        _ => Err(Error::Unavailable),
    }
}

/// One observer on the opening thread. Dropping it closes the native handle.
/// On orderly departure, announce [`Health::Left`] at the last local
/// incarnation through trusted discovery before dropping the detector.
///
/// ```compile_fail
/// use quorumkit::swim::Detector;
/// fn move_to_worker(observer: Detector) {
///     std::thread::spawn(move || drop(observer));
/// }
/// ```
pub struct Detector {
    handle: NonNull<c_void>,
    last: Frame,
}

impl Drop for Detector {
    fn drop(&mut self) {
        // SAFETY: Only open creates this owner. NonNull keeps it on the
        // opening thread. No borrowed frame escapes a call.
        let status = unsafe { quorumkit_swim_close(self.handle.as_ptr()) };
        debug_assert_eq!(status, 0);
    }
}

impl Settings {
    /// Open with up to 512 distinct remote IDs from trusted discovery.
    /// Read [`Detector::last_step`] for the initial view and timers.
    /// Use fresh node and boot numbers on restart.
    pub fn open(
        self,
        node: u64,
        boot: u64,
        now: u64,
        others: &[Report],
    ) -> Result<Detector, Error> {
        if others.len() > MAX_PEERS {
            return Err(Error::Invalid);
        }

        let options = Options {
            node,
            boot,
            wait: self.wait,
            period: self.period,
            grace: self.grace,
            copies: self.copies,
            room: self.room,
        };

        let rows: Vec<_> = others.iter().copied().map(RawReport::from).collect();
        let mut handle = ptr::null_mut();
        let mut last = MaybeUninit::uninit();

        // SAFETY: C borrows the options and rows for this call. The two
        // output slots are separate and writable.
        check(unsafe {
            quorumkit_swim_open(
                &options,
                now,
                rows.as_ptr(),
                rows.len(),
                &mut handle,
                last.as_mut_ptr(),
            )
        })?;

        // SAFETY: A successful open initialized the entire starting frame.
        let last = unsafe { last.assume_init() };
        Ok(Detector {
            handle: NonNull::new(handle).ok_or(Error::Unavailable)?,
            last,
        })
    }
}

impl Detector {
    /// Pick a live or suspected subject and up to 16 distinct helpers.
    /// Start at most one probe per period.
    pub fn probe(&mut self, now: u64, subject: u64, helpers: &[u64]) -> Result<Step, Error> {
        // SAFETY: The handle is exclusive. C borrows the helper slice for
        // this call and replaces the frame only on success.
        check(unsafe {
            quorumkit_swim_probe(
                self.handle.as_ptr(),
                now,
                subject,
                helpers.as_ptr(),
                helpers.len(),
                &mut self.last,
            )
        })?;

        self.last_step()
    }

    /// Authenticate the sender and pass the complete datagram for this hop.
    pub fn receive(&mut self, now: u64, sender: u64, data: &[u8]) -> Result<Step, Error> {
        // SAFETY: The handle is exclusive. C copies the datagram before
        // replacing the frame and does not keep the input pointer.
        check(unsafe {
            quorumkit_swim_receive(
                self.handle.as_ptr(),
                now,
                sender,
                data.as_ptr(),
                data.len(),
                &mut self.last,
            )
        })?;

        self.last_step()
    }

    /// Pass the original timer and the time the observer actually woke up.
    pub fn timeout(&mut self, now: u64, timer: Timer) -> Result<Step, Error> {
        // SAFETY: We own the handle and frame. C reads the timer during this call.
        check(unsafe {
            quorumkit_swim_timeout(self.handle.as_ptr(), now, &timer.into(), &mut self.last)
        })?;

        self.last_step()
    }

    /// Record a trusted update about another node in the starting list.
    pub fn notice(&mut self, now: u64, report: Report) -> Result<Step, Error> {
        // SAFETY: We own the handle and frame. C reads the report during this call.
        check(unsafe {
            quorumkit_swim_notice(self.handle.as_ptr(), now, &report.into(), &mut self.last)
        })?;

        self.last_step()
    }

    /// Copy the most recent successful step. Send each packet just once.
    pub fn last_step(&self) -> Result<Step, Error> {
        let frame = &self.last;

        if frame.packet_count > MAX_HELPERS
            || frame.timer_count > MAX_PEERS + 1
            || frame.change_count > MAX_PEERS
        {
            return Err(Error::Unavailable);
        }

        // SAFETY: The current frame borrows three arrays inside the live
        // handle, even at count zero. C initializes each prefix and sets
        // result to null or one observation. This borrow prevents updates.
        let (packets, timers, changes, result) = unsafe {
            (
                slice::from_raw_parts(frame.packets, frame.packet_count),
                slice::from_raw_parts(frame.timers, frame.timer_count),
                slice::from_raw_parts(frame.changes, frame.change_count),
                frame.result.as_ref(),
            )
        };

        let mut outgoing = Vec::with_capacity(packets.len());

        for packet in packets {
            if !(1..=MAX_PACKET).contains(&packet.size) {
                return Err(Error::Unavailable);
            }

            // SAFETY: The frame owns these initialized bytes until the
            // next successful event or close. We copy them under this borrow.
            let data = unsafe { slice::from_raw_parts(packet.data, packet.size) };

            outgoing.push(Packet {
                to: packet.to,
                data: data.to_vec(),
            });
        }

        Ok(Step {
            incarnation: frame.incarnation,
            outgoing,
            timers: timers
                .iter()
                .map(RawTimer::copy)
                .collect::<Result<_, _>>()?,
            changes: changes
                .iter()
                .map(RawView::copy)
                .collect::<Result<_, _>>()?,
            result: result.map(RawResult::copy).transpose()?,
        })
    }
}
