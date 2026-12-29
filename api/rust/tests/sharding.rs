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
