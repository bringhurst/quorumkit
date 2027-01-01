//! What did A send to its learners? Copy the counts before closing the voter.

use super::{Handle, LogPosition, PeerError, check};
use std::ffi::{c_int, c_void};
use std::mem::MaybeUninit;

/// Sender observations since this open. A decoded reply can be late or
/// negative. Only the receiving application can confirm activation.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct SnapshotTransfers {
    /// Whole native requests, one per destination.
    pub encoded: u64,
    /// Packet bytes including the route and term.
    pub request_bytes: u64,
    /// Largest encoded packet in bytes.
    pub peak_request_bytes: u64,
    /// Requests repeating a cut on the same replication row.
    pub retries: u64,
    /// Subset of request bytes spent on retries.
    pub retry_bytes: u64,
    /// Calls the host has yet to complete.
    pub outstanding: u64,
    /// Calls completed with a decoded reply.
    pub replies: u64,
    /// Calls completed without a reply or with a malformed one.
    pub no_reply: u64,
    /// Rate checks that asked the sender to wait before encoding.
    pub paced: u64,
    /// At least one total stopped at `u64::MAX`.
    pub saturated: bool,
    /// Last cut encoded on this open.
    pub latest: Option<LogPosition>,
}

#[repr(C)]
struct View {
    encoded: u64,
    request_bytes: u64,
    peak_request_bytes: u64,
    retries: u64,
    retry_bytes: u64,
    outstanding: u64,
    replies: u64,
    no_reply: u64,
    paced: u64,
    saturated: bool,
    latest: LogPosition,
}

unsafe extern "C" {
    fn quorumkit_raft_peer_snapshot_transfers(peer: *const c_void, out: *mut View) -> c_int;
}

impl Handle {
    pub fn snapshot_transfers(&self) -> Result<SnapshotTransfers, PeerError> {
        let mut out = MaybeUninit::<View>::uninit();
        // SAFETY: The voter lives through the call. Only success initializes
        // every field. The counters and position borrow no owner memory.
        let row = unsafe {
            check(quorumkit_raft_peer_snapshot_transfers(
                self.0.as_ptr(),
                out.as_mut_ptr(),
            ))?;
            out.assume_init()
        };
        Ok(SnapshotTransfers {
            encoded: row.encoded,
            request_bytes: row.request_bytes,
            peak_request_bytes: row.peak_request_bytes,
            retries: row.retries,
            retry_bytes: row.retry_bytes,
            outstanding: row.outstanding,
            replies: row.replies,
            no_reply: row.no_reply,
            paced: row.paced,
            saturated: row.saturated,
            latest: (row.latest.index != 0).then_some(row.latest),
        })
    }
}
