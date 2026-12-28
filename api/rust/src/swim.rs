//! Can B still help if A wakes up late?
//!
//! A pings C at 0 ms. At 3 ms A can ask B to try. If A wakes at 12 ms
//! with a deadline of 10 ms, expect a miss and no request to B.
//! See SWIM §§3.1, 4.1 and 4.2.
//!
//! Build the SDK with `QUORUMKIT_BUILD_SWIM=ON` and the crate with `swim`.
//! Start with trusted reports about a fixed set of honest peers. The host
//! chooses the samples, authenticates each hop and runs a monotone clock
//! per observer. A miss gives the observer no authority over a voting group.

mod native;

pub use native::Detector;
use std::fmt;

/// Use one time unit for the local clock and all three intervals.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Settings {
    /// Positive time to wait for a direct reply before asking for help.
    pub wait: u64,
    /// Time from probe start to deadline. Allow at least three waits.
    pub period: u64,
    /// Positive time from the first suspicion to local expiry.
    pub grace: u64,
    /// Maximum sends per report, including lost packets.
    pub copies: u64,
    /// Agree on 0 to 64 report slots per packet across all peers.
    pub room: u64,
}

/// What one observer has heard about a node.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Health {
    /// The node joined or refuted a suspicion.
    Alive,
    /// A probe missed or a peer reported a suspicion.
    Suspect,
    /// A suspicion expired here or another peer reported a death.
    Dead,
    /// The node announced its departure.
    Left,
}

/// Only the subject can raise its incarnation or announce a departure.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Report {
    /// Node named by the report.
    pub subject: u64,
    /// Subject's counter at the time of the report.
    pub incarnation: u64,
    /// State at that incarnation.
    pub state: Health,
}

/// One row of the observer's local view.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct View {
    /// Node that recorded this row.
    pub observer: u64,
    /// Latest report about the subject.
    pub report: Report,
    /// When the observer learned the report on its own clock.
    pub observed_at: u64,
}

/// Send once over an authenticated route or drop the whole packet.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Packet {
    /// Next hop.
    pub to: u64,
    /// Complete SWIM1 datagram.
    pub data: Vec<u8>,
}

/// What the observer plans to do when it wakes.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum TimerKind {
    /// Ask the selected helpers to try the subject.
    Ask,
    /// Check the probe deadline.
    Deadline,
    /// Check a local suspicion.
    Expire,
}

/// Pass the whole token back to [`Detector::timeout`].
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Timer {
    /// Probe phase or suspicion alarm.
    pub kind: TimerKind,
    /// Node that set the timer.
    pub observer: u64,
    /// Node under observation.
    pub subject: u64,
    /// Observer's boot number for a probe. Zero for a suspicion.
    pub boot: u64,
    /// Observer's probe number. Zero for a suspicion.
    pub sequence: u64,
    /// Suspected incarnation. Zero for a probe.
    pub incarnation: u64,
    /// Scheduled wake time on the observer's clock.
    pub due: u64,
}

/// Which answer arrived before the deadline?
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Outcome {
    /// No matching reply reached the observer in time.
    Missed,
    /// The subject answered the observer.
    Direct,
    /// This helper passed on the subject's answer.
    Relayed(u64),
}

/// One completed probe, timed on the observer's clock.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Observation {
    /// How the probe ended.
    pub outcome: Outcome,
    /// Node that started the probe.
    pub observer: u64,
    /// Node the observer tried to reach.
    pub subject: u64,
    /// Observer's boot number.
    pub boot: u64,
    /// Observer's probe number.
    pub sequence: u64,
    /// Subject's incarnation at probe start.
    pub incarnation: u64,
    /// When the observer started the probe.
    pub started: u64,
    /// Last instant to wait. An answer at this time is late.
    pub deadline: u64,
    /// When the observer handled the reply or timeout.
    pub observed_at: u64,
}

/// The host owns this step, even after it drops the detector.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Step {
    /// Current incarnation of the local node.
    pub incarnation: u64,
    /// Send or drop each packet once.
    pub outgoing: Vec<Packet>,
    /// Replace the entire timer set with these tokens.
    pub timers: Vec<Timer>,
    /// All starting rows on open. Later steps list only changes.
    pub changes: Vec<View>,
    /// Set only on the step that finished a probe.
    pub result: Option<Observation>,
}

/// Why the observer could not process an event.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Error {
    /// The detector rejected the input. The last step is still available.
    Invalid,
    /// A deadline or counter would overflow. Stop the detector.
    Exhausted,
    /// The native runtime could not start or return a complete step.
    Unavailable,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            Self::Invalid => "invalid SWIM input",
            Self::Exhausted => "SWIM clock or counter exhausted",
            Self::Unavailable => "SWIM detector unavailable",
        })
    }
}

impl std::error::Error for Error {}
