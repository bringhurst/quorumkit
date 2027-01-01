//! Did the image reach disk before the save failed? Keep the final
//! attempt even if a full batch has dropped the record.

use super::policy::{SnapshotAction, action};
use super::{EMPTY, Handle, check};
use crate::raft::{LogPosition, PeerError};
use std::ffi::{c_int, c_void};
use std::mem::MaybeUninit;
use std::time::Duration;

/// What the local snapshot writer finished on this attempt.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SaveResult {
    /// Both publication and the prefix edit finished.
    Complete,
    /// No compatible reader was configured.
    NoReader,
    /// Application state exceeded the size limit.
    TooLarge,
    /// No new cut was available.
    Refused,
    /// The driver could not choose the cut.
    SelectionFailed,
    /// The native image encoder failed.
    EncodingFailed,
    /// The new name did not reach disk.
    Unchanged,
    /// Either image may survive. Stop and inspect the store.
    Uncertain,
    /// The image is durable. Check the log on reopen.
    PublishedIncomplete,
}

/// One local save. Durations measure elapsed host time.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct SnapshotSave {
    /// The last step reached by the writer.
    pub result: SaveResult,
    /// Reason selected at admission. Direct saves use `Manual`.
    pub trigger: SnapshotAction,
    /// Inclusive position if the driver selected a cut.
    pub cut: Option<LogPosition>,
    /// Time of the event in milliseconds since opening the voter.
    pub owner_ms: u64,
    /// Number of application bytes offered.
    pub state_bytes: u64,
    /// Encoded bytes before file framing, zero if encoding never finished.
    pub image_bytes: u64,
    /// Whole operation including any log edit.
    pub elapsed: Duration,
    /// Time in the native encoder, zero if skipped.
    pub encode: Duration,
    /// Time publishing the image, zero if skipped.
    pub publish: Duration,
}

/// Attempts since the previous drain on this open.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct SnapshotSaves {
    /// Up to 16 saves in completion order.
    pub records: Vec<SnapshotSave>,
    /// Later saves missed by this batch. Stops at `u64::MAX`.
    pub dropped: u64,
}

#[repr(C)]
struct Save {
    result: u8,
    trigger: u8,
    cut: LogPosition,
    owner_ms: u64,
    state_bytes: u64,
    image_bytes: u64,
    elapsed_ns: u64,
    encode_ns: u64,
    publish_ns: u64,
}

impl Save {
    fn copy(&self) -> Result<SnapshotSave, PeerError> {
        let result = match self.result {
            1 => SaveResult::Complete,
            2 => SaveResult::NoReader,
            3 => SaveResult::TooLarge,
            4 => SaveResult::Refused,
            5 => SaveResult::SelectionFailed,
            6 => SaveResult::EncodingFailed,
            7 => SaveResult::Unchanged,
            8 => SaveResult::Uncertain,
            9 => SaveResult::PublishedIncomplete,
            _ => return Err(PeerError::Stopped),
        };

        Ok(SnapshotSave {
            result,
            trigger: action(self.trigger)?,
            cut: (self.cut.index != 0).then_some(self.cut),
            owner_ms: self.owner_ms,
            state_bytes: self.state_bytes,
            image_bytes: self.image_bytes,
            elapsed: Duration::from_nanos(self.elapsed_ns),
            encode: Duration::from_nanos(self.encode_ns),
            publish: Duration::from_nanos(self.publish_ns),
        })
    }
}

#[repr(C)]
pub(in crate::raft::peer) struct Batch {
    count: usize,
    dropped: u64,
    records: [Save; 16],
}

impl Batch {
    pub fn copy(&self) -> Result<SnapshotSaves, PeerError> {
        let rows = self.records.get(..self.count).ok_or(PeerError::Stopped)?;
        Ok(SnapshotSaves {
            records: rows.iter().map(Save::copy).collect::<Result<_, _>>()?,
            dropped: self.dropped,
        })
    }
}

unsafe extern "C" {
    fn quorumkit_raft_peer_latest_save(peer: *const c_void, out: *mut Save) -> c_int;
    fn quorumkit_raft_peer_take_saves(peer: *mut c_void, out: *mut Batch) -> c_int;
}

impl Handle {
    pub fn latest_save(&self) -> Result<Option<SnapshotSave>, PeerError> {
        let mut out = MaybeUninit::<Save>::uninit();
        // SAFETY: The voter is still open. Only success initializes out.
        let status = unsafe { quorumkit_raft_peer_latest_save(self.0.as_ptr(), out.as_mut_ptr()) };
        if status == EMPTY {
            return Ok(None);
        }
        check(status)?;
        // SAFETY: The completed record contains no borrowed pointers.
        unsafe { out.assume_init() }.copy().map(Some)
    }

    pub fn take_saves(&mut self) -> Result<Batch, PeerError> {
        let mut out = MaybeUninit::<Batch>::uninit();
        // SAFETY: This handle has one owner. The call initializes the
        // whole array on success, including all unused records.
        unsafe {
            check(quorumkit_raft_peer_take_saves(
                self.0.as_ptr(),
                out.as_mut_ptr(),
            ))?;
            Ok(out.assume_init())
        }
    }
}
