//! Alice gets Steve to C before losing power. Can Bob finish the write?

use quorumkit::abd::{Ack, Error, Group, Report, Request, Tag};

fn main() -> Result<(), Error> {
    let group = Group::new(3, 2, 2)?;
    let bob = Request {
        owner: 1,
        sequence: 1,
    };
    let steve = group.successor(0, 0, Tag::INITIAL)?;

    let reports = [
        Report {
            peer: 1,
            request: bob,
            tag: Tag::INITIAL,
        },
        Report {
            peer: 2,
            request: bob,
            tag: steve,
        },
    ];
    assert_eq!(group.select(bob, &reports[..1])?, None);
    let peer = group.select(bob, &reports)?.expect("B and C answered");
    let doors = [
        (Tag::INITIAL, "Gale"),
        (Tag::INITIAL, "Gale"),
        (steve, "Steve"),
    ];
    let (tag, name) = doors[peer as usize];

    // B saves Bob's copy. A later update reaches B before it replies.
    assert!(group.should_replace(Tag::INITIAL, tag, name == "Gale")?);
    let shirley = group.successor(0, steve.counter, Tag::INITIAL)?;
    let copies = [
        Ack {
            peer: 2,
            request: bob,
            requested: tag,
            saved: tag,
        },
        Ack {
            peer: 1,
            request: bob,
            requested: tag,
            saved: shirley,
        },
    ];
    assert!(!group.acknowledged(bob, tag, &copies[..1])?);
    assert!(group.acknowledged(bob, tag, &copies)?);

    println!("{name}");
    Ok(())
}
