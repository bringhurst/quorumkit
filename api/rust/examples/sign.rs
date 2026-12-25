//! Ada gets Steve to C before losing power. Can Bo finish the write?

use quorumkit::abd::{Ack, Error, Group, Report, Request, Tag};

fn main() -> Result<(), Error> {
    let shop = Group::new(3, 2, 2)?;
    let bo = Request {
        owner: 1,
        sequence: 1,
    };
    let steve = shop.successor(0, 0, Tag::INITIAL)?;

    let reports = [
        Report {
            peer: 1,
            request: bo,
            tag: Tag::INITIAL,
        },
        Report {
            peer: 2,
            request: bo,
            tag: steve,
        },
    ];
    assert_eq!(shop.select(bo, &reports[..1])?, None);
    let peer = shop.select(bo, &reports)?.expect("B and C answered");
    let doors = [
        (Tag::INITIAL, "Moon"),
        (Tag::INITIAL, "Moon"),
        (steve, "Steve"),
    ];
    let (tag, name) = doors[peer as usize];

    // B saves Bo's copy. A later order reaches B before it replies.
    assert!(shop.should_replace(Tag::INITIAL, tag, name == "Moon")?);
    let shirley = shop.successor(0, steve.counter, Tag::INITIAL)?;
    let copies = [
        Ack {
            peer: 2,
            request: bo,
            requested: tag,
            saved: tag,
        },
        Ack {
            peer: 1,
            request: bo,
            requested: tag,
            saved: shirley,
        },
    ];
    assert!(!shop.acknowledged(bo, tag, &copies[..1])?);
    assert!(shop.acknowledged(bo, tag, &copies)?);

    println!("{name}");
    Ok(())
}
