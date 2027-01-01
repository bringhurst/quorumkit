//! Did the learner activate the book twice after a lost reply? Count a
//! covered retry separately from the publication and the host callback.

use super::{Handle, LogPosition, PeerError, check};
use std::ffi::{c_int, c_void};
use std::mem::MaybeUninit;

/// Latest checked offer on this open.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum OfferOutcome {
    /// No remote offer.
    None,
    /// Waiting for the host decoder.
    Checking,
    /// The driver declined the offer.
    Refused,
    /// The commit already covered the cut.
    Covered,
    /// The install stopped before a reply was ready.
    Failed,
    /// The driver queued activation.
    Ready,
}

/// Publication of the last validated install.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum InstallPublication {
    /// No write started.
    NotWritten,
    /// The previous image is still in place.
    Unchanged,
    /// Either image may survive. Inspect the store before reopening.
    Uncertain,
    /// The new image reached disk.
    Published,
}

/// Raft's decision about the log above the cut.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SuffixDecision {
    /// No decision yet.
    Undecided,
    /// Keep the matching suffix.
    Keep,
    /// Discard the old log.
    Discard,
}

/// Last successful native step before returning to the host.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum InstallStep {
    /// No step succeeded.
    None,
    /// Published the image.
    Published,
    /// Removed the conflicting suffix.
    Truncated,
    /// Moved the log base.
    Compacted,
    /// The native load returned. Check `activated` for host completion.
    LoadReturned,
}

/// Receiver counters start at zero on each open and stop at `u64::MAX`.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Installations {
    /// Checked remote offers, including retries.
    pub offers: u64,
    /// Encoded image bytes across offers, excluding route headers.
    pub image_bytes: u64,
    /// Offers declined by Raft.
    pub refused: u64,
    /// Offers already covered by a commit.
    pub covered: u64,
    /// Candidates decoded by the application.
    pub validated: u64,
    /// Images published from those candidates.
    pub published: u64,
    /// Installs queued for activation.
    pub ready: u64,
    /// Activations completed by the host during installation.
    pub activated: u64,
    /// Activations completed from disk on reopen.
    pub reopened: u64,
    /// Most recent remote offer.
    pub latest: Option<LogPosition>,
    /// Outcome of that offer.
    pub outcome: OfferOutcome,
    /// Last validated install, even after a covered retry.
    pub publication: InstallPublication,
    /// Plan for that install.
    pub suffix: SuffixDecision,
    /// How far the install got.
    pub through: InstallStep,
    /// Position of the planned edit.
    pub cut: Option<LogPosition>,
    /// First visible index before the edit.
    pub first_index: Option<u64>,
}

#[repr(C)]
struct View {
    offers: u64,
    image_bytes: u64,
    refused: u64,
    covered: u64,
    validated: u64,
    published: u64,
    ready: u64,
    activated: u64,
    reopened: u64,
    latest: LogPosition,
    outcome: u8,
    publication: u8,
    suffix: u8,
    through: u8,
    cut: LogPosition,
    first_index: u64,
}

unsafe extern "C" {
    fn quorumkit_raft_peer_installations(peer: *const c_void, out: *mut View) -> c_int;
}

impl Handle {
    pub fn installations(&self) -> Result<Installations, PeerError> {
        let mut out = MaybeUninit::<View>::uninit();
        // SAFETY: The handle lives through this call. Success initializes
        // every field. No pointer into the voter escapes the copy.
        let view = unsafe {
            check(quorumkit_raft_peer_installations(
                self.0.as_ptr(),
                out.as_mut_ptr(),
            ))?;
            out.assume_init()
        };

        let outcome = match view.outcome {
            0 => OfferOutcome::None,
            1 => OfferOutcome::Checking,
            2 => OfferOutcome::Refused,
            3 => OfferOutcome::Covered,
            4 => OfferOutcome::Failed,
            5 => OfferOutcome::Ready,
            _ => return Err(PeerError::Stopped),
        };
        let publication = match view.publication {
            0 => InstallPublication::NotWritten,
            1 => InstallPublication::Unchanged,
            2 => InstallPublication::Uncertain,
            3 => InstallPublication::Published,
            _ => return Err(PeerError::Stopped),
        };
        let suffix = match view.suffix {
            0 => SuffixDecision::Undecided,
            1 => SuffixDecision::Keep,
            2 => SuffixDecision::Discard,
            _ => return Err(PeerError::Stopped),
        };
        let through = match view.through {
            0 => InstallStep::None,
            1 => InstallStep::Published,
            2 => InstallStep::Truncated,
            3 => InstallStep::Compacted,
            4 => InstallStep::LoadReturned,
            _ => return Err(PeerError::Stopped),
        };

        Ok(Installations {
            offers: view.offers,
            image_bytes: view.image_bytes,
            refused: view.refused,
            covered: view.covered,
            validated: view.validated,
            published: view.published,
            ready: view.ready,
            activated: view.activated,
            reopened: view.reopened,
            latest: (view.latest.index != 0).then_some(view.latest),
            outcome,
            publication,
            suffix,
            through,
            cut: (view.cut.index != 0).then_some(view.cut),
            first_index: (view.first_index != 0).then_some(view.first_index),
        })
    }
}
