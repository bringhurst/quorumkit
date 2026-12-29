//! Can one server answer twice? Try the same cases as tests/c/abd/sign.c.

use quorumkit::abd::{Ack, Error, Group, Report, Request, Tag};

const BOB: Request = Request {
    owner: 1,
    sequence: 1,
};
const STEVE: Tag = Tag {
    counter: 1,
    writer: 0,
};

#[test]
fn check_short_batches() {
    let boards = Group::new(5, 3, 3).unwrap();
    let report = Report {
        peer: 2,
        request: BOB,
        tag: STEVE,
    };
    let ack = Ack {
        peer: 2,
        request: BOB,
        requested: STEVE,
        saved: STEVE,
    };

    assert_eq!(boards.select(BOB, &[]), Ok(None));
    assert_eq!(boards.select(BOB, &[report]), Ok(None));
    assert_eq!(boards.acknowledged(BOB, STEVE, &[]), Ok(false));
    assert_eq!(boards.acknowledged(BOB, STEVE, &[ack]), Ok(false));

    let late = Request { sequence: 2, ..BOB };
    assert_eq!(boards.select(late, &[report]), Err(Error::Invalid));
    assert_eq!(boards.select(BOB, &[report, report]), Err(Error::Invalid));
    assert_eq!(
        boards.acknowledged(late, STEVE, &[ack]),
        Err(Error::Invalid)
    );
    assert_eq!(
        boards.acknowledged(BOB, STEVE, &[ack, ack]),
        Err(Error::Invalid)
    );
    assert_eq!(
        boards.acknowledged(BOB, Tag::INITIAL, &[ack]),
        Err(Error::Invalid)
    );

    let stale = Ack {
        saved: Tag::INITIAL,
        ..ack
    };
    assert_eq!(
        boards.acknowledged(BOB, STEVE, &[stale]),
        Err(Error::Invalid)
    );
}

#[test]
fn same_tag_requires_same_bytes() {
    let boards = Group::new(3, 2, 2).unwrap();

    assert_eq!(
        boards.should_replace(STEVE, STEVE, false),
        Err(Error::Conflict)
    );
    assert_eq!(boards.should_replace(STEVE, STEVE, true), Ok(false));
    assert_eq!(boards.should_replace(STEVE, Tag::INITIAL, false), Ok(false));
    assert_eq!(boards.should_replace(Tag::INITIAL, STEVE, false), Ok(true));
}

#[test]
fn last_writer_and_last_counter() {
    assert!(matches!(Group::new(5, 3, 2), Err(Error::Invalid)));
    assert!(matches!(Group::new(65, 33, 33), Err(Error::Invalid)));
    let boards = Group::new(64, 64, 1).unwrap();
    let reports: Vec<_> = (0..64)
        .rev()
        .map(|peer| Report {
            peer,
            request: BOB,
            tag: Tag {
                counter: 1,
                writer: peer,
            },
        })
        .collect();
    assert_eq!(boards.select(BOB, &reports), Ok(Some(63)));

    let last = i64::MAX as u64;
    let saved = boards.successor(63, last - 1, STEVE).unwrap();
    assert_eq!(
        saved,
        Tag {
            counter: last,
            writer: 63
        }
    );
    assert_eq!(boards.successor(0, 0, saved), Err(Error::Exhausted));
    assert_eq!(boards.successor(0, last, STEVE), Err(Error::Exhausted));
    assert_eq!(boards.successor(64, 0, STEVE), Err(Error::Invalid));
    assert_eq!(boards.successor(0, u64::MAX, STEVE), Err(Error::Invalid));
}
