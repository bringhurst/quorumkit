//! Exercise both sides of zero and release the index before reading the hits.

use quorumkit::sharding::{Error, Range, Ring, Row};

#[test]
fn range_edges() {
    let all = Range::new(0, 0);
    let across = Range::new(u64::MAX, 1);
    assert!(across.within(all));
    assert!(across.contains(u64::MAX) && across.contains(0) && !across.contains(1));
    assert_eq!(across.width(), 2);
    assert_eq!(all.width(), 1 << 64);

    let (a, b) = across.split(0).unwrap();
    assert!(!a.overlaps(b));
    assert_eq!(a.join(b), Some(across));
    assert_eq!(across.join(all), None);
    assert_eq!(across.split(1), None);

    assert_eq!(Range::partition(1 << 64, u64::MAX), Ok(a));
    assert_eq!(Range::partition(3, 0).unwrap().width(), all.width() / 3 + 1);
    for (count, index) in [(0, 0), (1 << 65, 0), (3, 3)] {
        assert_eq!(Range::partition(count, index), Err(Error::Invalid));
    }
}

fn row(start: u64, stop: u64, group: u64) -> Row {
    Row {
        range: Range::new(start, stop),
        group,
        generation: 2,
    }
}

#[test]
fn handoff() {
    let old = row(1042, 1046, 7);
    let neighbor = row(1046, 0, 9);
    let prior = Ring::cache(&[old, neighbor]).unwrap();
    let delayed = old.at_term(90);
    assert!(old.allows(1042, delayed, 90, false));
    assert!(!old.allows(1042, delayed, 90, true));
    assert_eq!(prior.reassign(old, 9, 2).unwrap_err(), Error::Invalid);

    let current = prior.reassign(old, 9, 3).unwrap();
    assert_eq!(prior.lookup(1042), Some(&old));
    drop(prior);

    let owner = *current.lookup(1042).unwrap();
    assert_eq!((owner.group, owner.generation), (9, 3));
    assert!(!owner.allows(1042, delayed, 1, false));
    assert!(owner.allows(1042, owner.at_term(1), 1, false));
    assert!(!owner.allows(1046, owner.at_term(1), 1, false));
    assert_eq!(current.lookup(1046), Some(&neighbor));
    assert_eq!(current.lookup(1041), None);
    assert_eq!(current.reassign(old, 5, 4).unwrap_err(), Error::Invalid);
}

#[test]
fn split_and_merge() {
    let old = row(0, 0, 7);
    let left = Row {
        generation: 3,
        ..row(0, 1 << 63, 7)
    };
    let right = Row {
        generation: 4,
        ..row(1 << 63, 0, 9)
    };
    let parent = Row {
        generation: 6,
        ..old
    };

    let map = Ring::complete(&[old]).unwrap();
    let halves = map.split(old, left, right).unwrap();
    assert_eq!(map.lookup(u64::MAX), Some(&old));
    assert_eq!(halves.lookup((1 << 63) - 1), Some(&left));
    assert_eq!(halves.lookup(1 << 63), Some(&right));
    assert_eq!(halves.overlaps(old.range), [right, left]);

    // An approved merge names both assignments. Moving one half invalidates it.
    let moved = halves.reassign(right, 8, 5).unwrap();
    assert_eq!(
        moved.merge(left, right, parent).unwrap_err(),
        Error::Invalid
    );
    let current = *moved.lookup(u64::MAX).unwrap();
    let merged = moved.merge(left, current, parent).unwrap();
    drop(moved);
    assert_eq!(merged.lookup(0), Some(&parent));
    assert_eq!(merged.lookup(u64::MAX), Some(&parent));
    assert!(!parent.allows(0, old.at_term(90), 90, false));
}

#[test]
fn ownership() {
    let a = row(0, 4, 7);
    let b = row(4, 8, 8);
    let c = row(8, 0, u64::MAX);
    let d = row(8, 12, 9);
    let ring = Ring::complete(&[b, c, a]).unwrap();
    assert_eq!(ring.lookup(0), Some(&a));
    assert_eq!(ring.lookup(4), Some(&b));
    assert_eq!(ring.lookup(u64::MAX), Some(&c));

    let hits = ring.overlaps(Range::new(6, 10));
    drop(ring);
    assert_eq!(hits, [c, b]);

    let partial = Ring::cache(&[a, d]).unwrap();
    assert_eq!(partial.lookup(6), None);
    assert_eq!(partial.overlaps(Range::new(10, 0)), [d]);
    assert_eq!(Ring::complete(&[a, d]).unwrap_err(), Error::Invalid);
    assert_eq!(Ring::cache(&[c, d]).unwrap_err(), Error::Invalid);
    assert_eq!(Ring::cache(&[]).unwrap().lookup(0), None);

    let all = row(0, 0, 7);
    assert_eq!(Ring::complete(&[all]).unwrap().lookup(0), Some(&all));
}
