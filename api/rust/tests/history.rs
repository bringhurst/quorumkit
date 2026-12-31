//! Follow one correction across a short read and a compacted prefix.
use quorumkit::history::{Error, Reading, Verdict, check_log};

#[test]
fn compare() {
    let north = Reading::new(7, 10, &[b"x", b"y"]);
    let mut south = Reading::new(7, 20, &[b"x"]);
    assert_eq!(
        check_log(north, south),
        Ok(Verdict::Agreement { length: 1 })
    );

    south.records = &[b"x", b"z"];
    let mismatch = Verdict::Conflict {
        offset: 1,
        left: (10, b"y"),
        right: (20, b"z"),
    };
    assert_eq!(check_log(north, south), Ok(mismatch));

    south.records = &[b"z"];
    south.base = 1;
    let gap = Verdict::MissingPrefix {
        reader: 20,
        length: 1,
    };
    assert_eq!(check_log(north, south), Ok(gap));
    assert_eq!(check_log(south, north), Ok(gap));

    south.prior = &[b"x"];
    assert_eq!(check_log(north, south), Ok(mismatch));
    south.log = 8;
    assert_eq!(check_log(north, south), Err(Error::Invalid));
}

#[test]
fn binary_records() {
    let mut a = Reading::new(u64::MAX, 1, &[b"\x00\xff", b""]);
    let mut b = Reading::new(u64::MAX, 2, &[b"\x00\xff", b"\0"]);
    assert_eq!(
        check_log(a, b),
        Ok(Verdict::Conflict {
            offset: 1,
            left: (1, b""),
            right: (2, b"\0"),
        })
    );

    a.base = u64::MAX;
    b.base = 1;
    assert_eq!(
        check_log(a, b),
        Ok(Verdict::MissingPrefix {
            reader: 1,
            length: u64::MAX
        })
    );
}
