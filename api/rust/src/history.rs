//! Compare two committed readings of the same log without starting a peer.
//!
//! ```
//! use quorumkit::history::{Reading, Verdict, check_log};
//!
//! let north = Reading::new(7, 10, &[b"Dave", b"Steve"]);
//! let south = Reading::new(7, 20, &[b"Dave"]);
//! assert_eq!(check_log(north, south)?, Verdict::Agreement { length: 1 });
//! # Ok::<(), quorumkit::history::Error>(())
//! ```

use crate::bytes::Bytes;
use std::fmt;

/// Offsets count records from zero, including records with no bytes.
#[derive(Clone, Copy, Debug)]
pub struct Reading<'a> {
    /// Identity of the log across restarts.
    pub log: u64,
    /// Label for this reader in the recording.
    pub reader: u64,
    /// Committed records starting at `base`.
    pub records: &'a [&'a [u8]],
    /// First offset still available after compaction.
    pub base: u64,
    /// Trusted records from this reader covering `[0, base)`, if available.
    pub prior: &'a [&'a [u8]],
}

impl<'a> Reading<'a> {
    /// Start a reading at offset zero.
    pub fn new(log: u64, reader: u64, records: &'a [&'a [u8]]) -> Self {
        Self {
            log,
            reader,
            records,
            base: 0,
            prior: &[],
        }
    }

    // The checker reports a mismatch only after checking both prefix lengths.
    fn at(self, offset: u64) -> &'a [u8] {
        if offset < self.base {
            self.prior[offset as usize]
        } else {
            self.records[(offset - self.base) as usize]
        }
    }
}

/// A conflict borrows both values from the input readings.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Verdict<'a> {
    /// The readings agree on the positions they both cover.
    Agreement {
        /// Number of matching records from zero.
        length: u64,
    },
    /// The first position with different bytes.
    Conflict {
        /// Zero-based record offset.
        offset: u64,
        /// First reader ID and bytes.
        left: (u64, &'a [u8]),
        /// Second reader ID and bytes.
        right: (u64, &'a [u8]),
    },
    /// The reader needs its own trusted prefix before comparison.
    MissingPrefix {
        /// Reader ID.
        reader: u64,
        /// Number of records needed from offset zero.
        length: u64,
    },
}

/// Why the checker could not compare the readings.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Error {
    /// The readings name different logs or exceed the native size limit.
    Invalid,
    /// The Lean runtime could not start.
    Unavailable,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            Self::Invalid => "expected two readings of the same log",
            Self::Unavailable => "could not start the Lean runtime",
        })
    }
}

impl std::error::Error for Error {}

#[repr(C)]
struct Records {
    data: *const Bytes,
    count: usize,
}

#[repr(C)]
struct View {
    log: u64,
    reader: u64,
    base: u64,
    prior: Records,
    records: Records,
}

// Build one descriptor array per reading. The byte slices belong to the caller.
fn descriptors(reading: Reading<'_>) -> Vec<Bytes> {
    reading
        .prior
        .iter()
        .chain(reading.records)
        .map(|bytes| Bytes::borrow(bytes))
        .collect()
}

fn view(reading: Reading<'_>, bytes: &[Bytes]) -> View {
    let (prior, records) = bytes.split_at(reading.prior.len());
    View {
        log: reading.log,
        reader: reading.reader,
        base: reading.base,
        prior: Records {
            data: prior.as_ptr(),
            count: prior.len(),
        },
        records: Records {
            data: records.as_ptr(),
            count: records.len(),
        },
    }
}

/// Compare the committed prefixes. An agreement makes no claim about freshness.
pub fn check_log<'a>(left: Reading<'a>, right: Reading<'a>) -> Result<Verdict<'a>, Error> {
    let a = descriptors(left);
    let b = descriptors(right);
    let mut offset = 0;

    // SAFETY: Both descriptor arrays and all borrowed bytes live through the
    // call. C writes one u64 and keeps no pointers after returning.
    let status = unsafe { quorumkit_check_log(&view(left, &a), &view(right, &b), &mut offset) };
    match status {
        0 => Ok(Verdict::Agreement { length: offset }),
        1 => Ok(Verdict::Conflict {
            offset,
            left: (left.reader, left.at(offset)),
            right: (right.reader, right.at(offset)),
        }),
        2 | 3 => Ok(Verdict::MissingPrefix {
            reader: if status == 2 {
                left.reader
            } else {
                right.reader
            },
            length: offset,
        }),
        4 => Err(Error::Invalid),
        _ => Err(Error::Unavailable),
    }
}

#[link(name = "quorumkit_native")]
unsafe extern "C" {
    fn quorumkit_check_log(left: *const View, right: *const View, offset: *mut u64) -> i32;
}
