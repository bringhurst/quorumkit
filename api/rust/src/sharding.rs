//! Route a 64-bit key through a complete map or a cache with gaps.
//!
//! ```
//! use quorumkit::sharding::{Range, Ring, Row};
//!
//! let row = Row { range: Range::new(8, 12), group: 7, generation: 1 };
//! let cache = Ring::cache(&[row])?;
//! assert_eq!(cache.lookup(10), Some(&row));
//! assert_eq!(cache.lookup(12), None);
//! # Ok::<(), quorumkit::sharding::Error>(())
//! ```

use std::ffi::c_void;
use std::fmt;
use std::ptr::{self, NonNull};

const SIZE: u128 = 1 << 64;

/// Why a ring or partition could not be built.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Error {
    /// Invalid count, index or assignment, including a stale epoch.
    Invalid,
    /// The native library could not allocate the index.
    NoMemory,
    /// The partition rule could not start the Lean runtime.
    Unavailable,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            Self::Invalid => "invalid partition or range map",
            Self::NoMemory => "could not allocate the ring",
            Self::Unavailable => "could not start the Lean runtime",
        })
    }
}

impl std::error::Error for Error {}

fn check(status: i32) -> Result<(), Error> {
    match status {
        0 => Ok(()),
        1 => Err(Error::Invalid),
        2 => Err(Error::NoMemory),
        _ => Err(Error::Unavailable),
    }
}

/// A clockwise range. Equal endpoints cover the entire ring.
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Range {
    /// First key in the range.
    pub start: u64,
    /// Exclusive end.
    pub stop: u64,
}

impl Range {
    /// Walk from `start` up to `stop`, wrapping at zero.
    pub const fn new(start: u64, stop: u64) -> Self {
        Self { start, stop }
    }

    /// Is the key in this range?
    pub fn contains(self, key: u64) -> bool {
        // SAFETY: all fields pass by value and every bit pattern is valid.
        unsafe { quorumkit_range_contains(self, key) }
    }

    /// Do the two ranges share any keys?
    pub fn overlaps(self, other: Self) -> bool {
        // SAFETY: both ranges pass by value.
        unsafe { quorumkit_range_overlaps(self, other) }
    }

    /// Does `outer` contain every key in this range?
    pub fn within(self, outer: Self) -> bool {
        // SAFETY: both ranges pass by value.
        unsafe { quorumkit_range_within(self, outer) }
    }

    /// Count all the keys, including the full turn of 2^64.
    pub fn width(self) -> u128 {
        // SAFETY: Count matches the low word and full flag in the C header.
        let count = unsafe { quorumkit_range_width(self) };
        if count.full { SIZE } else { count.low.into() }
    }

    /// Give the cut to the second child. Both children must have keys.
    pub fn split(self, cut: u64) -> Option<(Self, Self)> {
        let mut parts = [self; 2];
        // SAFETY: C writes two consecutive ranges on success.
        let ok = unsafe { quorumkit_range_split(self, cut, parts.as_mut_ptr()) };
        ok.then_some((parts[0], parts[1]))
    }

    /// Join disjoint neighbors in clockwise order.
    pub fn join(self, next: Self) -> Option<Self> {
        let mut joined = self;
        // SAFETY: joined lives through the call. C writes one range.
        let ok = unsafe { quorumkit_range_join(self, next, &mut joined) };
        ok.then_some(joined)
    }

    /// Pick one of 1 to 2^64 rows by its zero-based index. The partition
    /// starts at zero. The first rows get any extra keys.
    pub fn partition(count: u128, index: u64) -> Result<Self, Error> {
        if !(1..=SIZE).contains(&count) {
            return Err(Error::Invalid);
        }

        let size = Count {
            low: count as u64,
            full: count == SIZE,
        };
        let mut row = Self::new(0, 0);
        // SAFETY: C writes one range on success. Only 2^64 sets the high bit.
        check(unsafe { quorumkit_range_partition(size, index, &mut row) })?;
        Ok(row)
    }
}

/// One assignment of a key range to a replica group.
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Row {
    /// Keys held by the group.
    pub range: Range,
    /// Replica group ID.
    pub group: u64,
    /// Ownership generation of this assignment.
    pub generation: u64,
}

/// The target group, assignment epoch and Raft term on a request.
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Route {
    /// Replica group to contact.
    pub group: u64,
    /// Assignment epoch for the key.
    pub generation: u64,
    /// Term of the target group.
    pub term: u64,
}

impl Row {
    /// Request a write from this assignment in the given term.
    pub fn at_term(self, term: u64) -> Route {
        Route {
            group: self.group,
            generation: self.generation,
            term,
        }
    }

    /// Check the key and route at the receiver, in the same step as the write.
    pub fn allows(self, key: u64, request: Route, term: u64, retired: bool) -> bool {
        // SAFETY: the C ABI takes the row and route by value.
        unsafe { quorumkit_row_allows(self, term, retired, key, request) }
    }
}

/// An immutable index. Construction copies the rows and rejects overlaps.
#[derive(Debug)]
pub struct Ring(NonNull<c_void>);

// SAFETY: the C index owns only its row array and can be freed on any thread.
unsafe impl Send for Ring {}
// SAFETY: all operations on a live index read immutable storage.
unsafe impl Sync for Ring {}

impl Ring {
    /// Build a partial map. An empty cache misses every key.
    pub fn cache(rows: &[Row]) -> Result<Self, Error> {
        Self::create(rows, false)
    }

    /// Require one owner for every key.
    pub fn complete(rows: &[Row]) -> Result<Self, Error> {
        Self::create(rows, true)
    }

    fn create(rows: &[Row], complete: bool) -> Result<Self, Error> {
        let mut out = ptr::null_mut();
        // SAFETY: the slice lives through the copy. On success we own out.
        check(unsafe { quorumkit_ring_create(rows.as_ptr(), rows.len(), complete, &mut out) })?;
        NonNull::new(out).map(Self).ok_or(Error::Unavailable)
    }

    /// Copy this index with a new assignment. Require the exact old row and a
    /// later epoch. Commit the map and fence the old writer before serving it.
    pub fn reassign(&self, expected: Row, group: u64, generation: u64) -> Result<Self, Error> {
        let mut out = ptr::null_mut();
        // SAFETY: self keeps the source alive. A successful call creates a new owner.
        check(unsafe {
            quorumkit_ring_reassign(self.0.as_ptr(), expected, group, generation, &mut out)
        })?;
        NonNull::new(out).map(Self).ok_or(Error::Unavailable)
    }

    /// Replace an exact assignment with equal clockwise halves. Each half
    /// needs a later epoch. Fence the old writer before serving either half.
    pub fn split(&self, expected: Row, left: Row, right: Row) -> Result<Self, Error> {
        let mut out = ptr::null_mut();

        // SAFETY: the source stays alive. The returned index owns its rows.
        check(unsafe { quorumkit_ring_split(self.0.as_ptr(), expected, left, right, &mut out) })?;
        NonNull::new(out).map(Self).ok_or(Error::Unavailable)
    }

    /// Merge the two exact halves under an epoch later than both source
    /// epochs. Fence both writers before serving the new assignment.
    pub fn merge(&self, left: Row, right: Row, parent: Row) -> Result<Self, Error> {
        let mut out = ptr::null_mut();

        // SAFETY: the source stays alive. The returned index owns its rows.
        check(unsafe { quorumkit_ring_merge(self.0.as_ptr(), left, right, parent, &mut out) })?;
        NonNull::new(out).map(Self).ok_or(Error::Unavailable)
    }

    /// Borrow the unique row or return `None` for a gap in a cache.
    pub fn lookup(&self, key: u64) -> Option<&Row> {
        // SAFETY: the pointer is null or points into the immutable index.
        // Borrowing self keeps that index alive as long as the row.
        unsafe { quorumkit_ring_lookup(self.0.as_ptr(), key).as_ref() }
    }

    /// Copy each hit once in order of exclusive end.
    pub fn overlaps(&self, query: Range) -> Vec<Row> {
        // SAFETY: the first call requests only a count. C writes up to that
        // many rows on the second call. This index cannot change in between.
        unsafe {
            let count = quorumkit_ring_overlaps(self.0.as_ptr(), query, ptr::null_mut(), 0);
            let mut hits = Vec::with_capacity(count);
            let written = quorumkit_ring_overlaps(self.0.as_ptr(), query, hits.as_mut_ptr(), count);
            hits.set_len(written.min(count));
            hits
        }
    }
}

impl Drop for Ring {
    fn drop(&mut self) {
        // SAFETY: the sole owner drops after all row borrows end.
        unsafe { quorumkit_ring_destroy(self.0.as_ptr()) }
    }
}

#[repr(C)]
struct Count {
    low: u64,
    full: bool,
}

#[link(name = "quorumkit_native")]
unsafe extern "C" {
    fn quorumkit_range_contains(range: Range, key: u64) -> bool;
    fn quorumkit_range_overlaps(range: Range, other: Range) -> bool;
    fn quorumkit_range_within(range: Range, outer: Range) -> bool;
    fn quorumkit_range_width(range: Range) -> Count;
    fn quorumkit_range_split(range: Range, cut: u64, parts: *mut Range) -> bool;
    fn quorumkit_range_join(range: Range, next: Range, joined: *mut Range) -> bool;
    fn quorumkit_range_partition(count: Count, index: u64, row: *mut Range) -> i32;
    fn quorumkit_ring_create(
        rows: *const Row,
        count: usize,
        complete: bool,
        out: *mut *mut c_void,
    ) -> i32;
    fn quorumkit_ring_destroy(ring: *mut c_void);
    fn quorumkit_row_allows(
        current: Row,
        term: u64,
        retired: bool,
        key: u64,
        request: Route,
    ) -> bool;
    fn quorumkit_ring_reassign(
        ring: *const c_void,
        expected: Row,
        group: u64,
        generation: u64,
        out: *mut *mut c_void,
    ) -> i32;
    fn quorumkit_ring_split(
        ring: *const c_void,
        expected: Row,
        left: Row,
        right: Row,
        out: *mut *mut c_void,
    ) -> i32;
    fn quorumkit_ring_merge(
        ring: *const c_void,
        left: Row,
        right: Row,
        parent: Row,
        out: *mut *mut c_void,
    ) -> i32;
    fn quorumkit_ring_lookup(ring: *const c_void, key: u64) -> *const Row;
    fn quorumkit_ring_overlaps(
        ring: *const c_void,
        query: Range,
        hits: *mut Row,
        capacity: usize,
    ) -> usize;
}
