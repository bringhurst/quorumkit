//! Can a fee trigger a cut now? Give the driver one owner tick and
//! return its decision with the prefix it measured.

use super::{Handle, LogPosition, PeerError, SnapshotRate, check};
use std::ffi::{c_int, c_void};
use std::mem::MaybeUninit;
use std::time::{Duration, Instant};

/// Omitted thresholds are off. Every enabled limit must be positive.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct SnapshotPolicy {
    /// Applied entries above the cut.
    pub max_log_entries: Option<u64>,
    /// Encoded bytes of those entries.
    pub max_log_bytes: Option<u64>,
    /// Age of the oldest change, in whole milliseconds.
    pub max_age: Option<Duration>,
    /// Minimum applied entries for a count or byte trigger.
    pub min_gap: u64,
}

impl Default for SnapshotPolicy {
    fn default() -> Self {
        Self {
            max_log_entries: None,
            max_log_bytes: None,
            max_age: None,
            min_gap: 1,
        }
    }
}

/// Which local check to run.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(u8)]
pub enum SnapshotCheck {
    /// Use the configured thresholds.
    Routine,
    /// The host asked for a new snapshot.
    Manual,
    /// Storage pressure can bypass the gap.
    Pressure,
}

/// Reason to wait or start a capture.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SnapshotAction {
    /// The current image already covers the last applied entry.
    Unchanged,
    /// The next deadline would overflow the owner clock.
    ClockLimit,
    /// No trigger fired.
    Wait,
    /// The store has no encoded byte count.
    MissingBytes,
    /// The owner requested a cut.
    Manual,
    /// The host reported storage pressure.
    Pressure,
    /// Pending work has no trusted age on this open.
    Recovered,
    /// The oldest change reached the age limit.
    Age,
    /// The applied entry count reached its limit.
    Entries,
    /// The encoded byte count reached its limit.
    Bytes,
}

/// One interval of the log.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct LogSize {
    /// Number of entries, including no-ops.
    pub entries: u64,
    /// Encoded size where available.
    pub bytes: Option<u64>,
}

/// A sample splits the log at the inclusive applied index.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct LogUsage {
    /// Latest published base.
    pub snapshot: Option<LogPosition>,
    /// Last applied index including no-ops.
    pub applied: u64,
    /// Last log position, possibly uncommitted.
    pub tip: Option<LogPosition>,
    /// Entries above the base through the applied index.
    pub since_snapshot: LogSize,
    /// Entries above the applied index through the tip.
    pub waiting: LogSize,
    /// Last applied command or voter change above the base.
    pub latest_change: Option<u64>,
    /// First such change on the local clock. Its time can be unknown after reopen.
    pub oldest: Option<Instant>,
}

/// One decision without starting a writer or arming a timer.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct SnapshotPlan {
    /// Reason for the decision.
    pub action: SnapshotAction,
    /// The sample checked by the rule.
    pub usage: LogUsage,
    /// Next age check, even if the byte count was missing.
    pub deadline: Option<Instant>,
}

impl SnapshotPlan {
    /// Can the host request a cut after reserving space?
    pub fn due(&self) -> bool {
        use SnapshotAction::*;
        matches!(
            self.action,
            Manual | Pressure | Recovered | Age | Entries | Bytes
        )
    }
}

#[repr(C)]
struct Threshold {
    enabled: bool,
    value: u64,
}

fn limit(value: Option<u64>) -> Threshold {
    Threshold {
        enabled: value.is_some(),
        value: value.unwrap_or(0),
    }
}

#[repr(C)]
pub(super) struct Policy {
    entries: Threshold,
    bytes: Threshold,
    age: Threshold,
    gap: u64,
}

#[repr(C)]
struct Advice {
    action: u8,
    deadline_ms: u64,
    snapshot: LogPosition,
    tip: LogPosition,
    applied: u64,
    applied_bytes: u64,
    waiting_bytes: u64,
    latest_change: u64,
    oldest_ms: u64,
    has_bytes: bool,
    has_oldest: bool,
}

unsafe extern "C" {
    fn quorumkit_raft_peer_pace_snapshot_transfers(
        handle: *mut c_void,
        rate: u64,
        burst: u64,
    ) -> c_int;
    fn quorumkit_raft_peer_plan_snapshot(
        handle: *mut c_void,
        now: u64,
        policy: *const Policy,
        request: u8,
        out: *mut Advice,
    ) -> c_int;
}

pub(super) fn action(tag: u8) -> Result<SnapshotAction, PeerError> {
    Ok(match tag {
        1 => SnapshotAction::Unchanged,
        2 => SnapshotAction::ClockLimit,
        3 => SnapshotAction::Wait,
        4 => SnapshotAction::MissingBytes,
        5 => SnapshotAction::Manual,
        6 => SnapshotAction::Pressure,
        7 => SnapshotAction::Recovered,
        8 => SnapshotAction::Age,
        9 => SnapshotAction::Entries,
        10 => SnapshotAction::Bytes,
        _ => return Err(PeerError::Stopped),
    })
}

impl Advice {
    fn copy(self, start: Instant) -> Result<SnapshotPlan, PeerError> {
        let action = action(self.action)?;
        let time = |ms| {
            start
                .checked_add(Duration::from_millis(ms))
                .ok_or(PeerError::Invalid)
        };
        let usage = LogUsage {
            snapshot: (self.snapshot.index != 0).then_some(self.snapshot),
            applied: self.applied,
            tip: (self.tip.index != 0).then_some(self.tip),
            since_snapshot: LogSize {
                entries: self
                    .applied
                    .checked_sub(self.snapshot.index)
                    .ok_or(PeerError::Stopped)?,
                bytes: self.has_bytes.then_some(self.applied_bytes),
            },
            waiting: LogSize {
                entries: self
                    .tip
                    .index
                    .checked_sub(self.applied)
                    .ok_or(PeerError::Stopped)?,
                bytes: self.has_bytes.then_some(self.waiting_bytes),
            },
            latest_change: (self.latest_change != 0).then_some(self.latest_change),
            oldest: self.has_oldest.then(|| time(self.oldest_ms)).transpose()?,
        };
        let deadline = (self.deadline_ms != 0)
            .then(|| time(self.deadline_ms))
            .transpose()?;
        Ok(SnapshotPlan {
            action,
            usage,
            deadline,
        })
    }
}

// Both age and replay deadlines use whole ticks on the voter clock.
pub(super) fn whole_millis(duration: Duration) -> Result<u64, PeerError> {
    let ms = u64::try_from(duration.as_millis()).map_err(|_| PeerError::Invalid)?;
    if Duration::from_millis(ms) != duration {
        return Err(PeerError::Invalid);
    }
    Ok(ms)
}

impl TryFrom<SnapshotPolicy> for Policy {
    type Error = PeerError;

    fn try_from(limits: SnapshotPolicy) -> Result<Self, PeerError> {
        let age = limits.max_age.map(whole_millis).transpose()?;
        Ok(Self {
            entries: limit(limits.max_log_entries),
            bytes: limit(limits.max_log_bytes),
            age: limit(age),
            gap: limits.min_gap,
        })
    }
}

impl Handle {
    pub fn pace_snapshot_transfers(&mut self, rate: SnapshotRate) -> Result<(), PeerError> {
        // SAFETY: The voter is exclusively borrowed. C copies both counters.
        check(unsafe {
            quorumkit_raft_peer_pace_snapshot_transfers(
                self.0.as_ptr(),
                rate.bytes_per_second,
                rate.burst_bytes,
            )
        })
    }

    pub fn plan_snapshot(
        &mut self,
        start: Instant,
        now: u64,
        limits: SnapshotPolicy,
        request: SnapshotCheck,
    ) -> Result<SnapshotPlan, PeerError> {
        let policy = Policy::try_from(limits)?;
        let mut out = MaybeUninit::<Advice>::uninit();
        // SAFETY: The voter is exclusively borrowed through this call.
        // The policy and output are local and success writes every field.
        unsafe {
            check(quorumkit_raft_peer_plan_snapshot(
                self.0.as_ptr(),
                now,
                &policy,
                request as u8,
                out.as_mut_ptr(),
            ))?;
            out.assume_init().copy(start)
        }
    }
}
