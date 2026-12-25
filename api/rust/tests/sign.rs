//! Can one server answer twice? Try the same cases as tests/c/abd/sign.c.

use quorumkit::abd::{Ack, Error, Group, Report, Request, Tag};

const BO: Request = Request {
    owner: 1,
    sequence: 1,
};
const STEVE: Tag = Tag {
    counter: 1,
    writer: 0,
};

#[test]
fn check_short_batches() {
    let shop = Group::new(5, 3, 3).unwrap();
    let report = Report {
        peer: 2,
        request: BO,
        tag: STEVE,
    };
    let ack = Ack {
        peer: 2,
        request: BO,
        requested: STEVE,
        saved: STEVE,
    };

    assert_eq!(shop.select(BO, &[]), Ok(None));
    assert_eq!(shop.select(BO, &[report]), Ok(None));
    assert_eq!(shop.acknowledged(BO, STEVE, &[]), Ok(false));
    assert_eq!(shop.acknowledged(BO, STEVE, &[ack]), Ok(false));

    let late = Request { sequence: 2, ..BO };
    assert_eq!(shop.select(late, &[report]), Err(Error::Invalid));
    assert_eq!(shop.select(BO, &[report, report]), Err(Error::Invalid));
    assert_eq!(shop.acknowledged(late, STEVE, &[ack]), Err(Error::Invalid));
    assert_eq!(
        shop.acknowledged(BO, STEVE, &[ack, ack]),
        Err(Error::Invalid)
    );
    assert_eq!(
        shop.acknowledged(BO, Tag::INITIAL, &[ack]),
        Err(Error::Invalid)
    );

    let stale = Ack {
        saved: Tag::INITIAL,
        ..ack
    };
    assert_eq!(shop.acknowledged(BO, STEVE, &[stale]), Err(Error::Invalid));
}

#[test]
fn same_tag_requires_same_bytes() {
    let shop = Group::new(3, 2, 2).unwrap();

    assert_eq!(
        shop.should_replace(STEVE, STEVE, false),
        Err(Error::Conflict)
    );
    assert_eq!(shop.should_replace(STEVE, STEVE, true), Ok(false));
    assert_eq!(shop.should_replace(STEVE, Tag::INITIAL, false), Ok(false));
    assert_eq!(shop.should_replace(Tag::INITIAL, STEVE, false), Ok(true));
}

#[test]
fn last_writer_and_last_counter() {
    assert!(matches!(Group::new(5, 3, 2), Err(Error::Invalid)));
    assert!(matches!(Group::new(65, 33, 33), Err(Error::Invalid)));
    let shop = Group::new(64, 64, 1).unwrap();
    let reports: Vec<_> = (0..64)
        .rev()
        .map(|peer| Report {
            peer,
            request: BO,
            tag: Tag {
                counter: 1,
                writer: peer,
            },
        })
        .collect();
    assert_eq!(shop.select(BO, &reports), Ok(Some(63)));

    let last = i64::MAX as u64;
    let saved = shop.successor(63, last - 1, STEVE).unwrap();
    assert_eq!(
        saved,
        Tag {
            counter: last,
            writer: 63
        }
    );
    assert_eq!(shop.successor(0, 0, saved), Err(Error::Exhausted));
    assert_eq!(shop.successor(0, last, STEVE), Err(Error::Exhausted));
    assert_eq!(shop.successor(64, 0, STEVE), Err(Error::Invalid));
    assert_eq!(shop.successor(0, u64::MAX, STEVE), Err(Error::Invalid));
}
