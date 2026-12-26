//! Can a fresh write steal an old receipt? Run the C power cuts through
//! the safe Rust calls. Only a wait on the original number can finish it.

use quorumkit::Codec;
use quorumkit::abd::{Error, ReadResult, Request, Simulation, Tag, WriteReceipt, Writers};
use std::time::Duration;

#[test]
fn a_read_carries_steve_to_another_majority() -> Result<(), Error> {
    let mut shop = Simulation::new(Writers::One(0), String::from("Moon"))?;
    shop.crash(1)?;
    shop.crash(2)?;

    let Err(Error::WriteUnknown(ada)) = shop.write(0, "Steve") else {
        panic!("one door cannot issue a receipt");
    };
    assert_eq!(shop.write(0, "Shirley"), Err(Error::Busy));

    shop.crash(0)?;
    shop.restart(0)?;
    assert_eq!(ada.wait(&mut shop), Err(Error::Invalid));
    shop.restart(1)?;
    assert_eq!(shop.write(1, "Shirley"), Err(Error::NotWriter));
    assert_eq!(shop.read(1)?, "Steve");

    shop.crash(0)?;
    shop.restart(2)?;
    assert_eq!(shop.read(2)?, "Steve");
    Ok(())
}

#[test]
fn wait_again_for_the_same_receipt() -> Result<(), Error> {
    let mut shop = Simulation::new(Writers::One(0), String::from("Moon"))?;
    shop.crash(1)?;
    shop.crash(2)?;
    let first = shop.begin_write(0, "Steve")?;
    assert_eq!(first.wait(&mut shop), Err(Error::WriteUnknown(first)));

    shop.restart(1)?;
    shop.set_timeout(Duration::from_millis(1))?;
    assert_eq!(first.wait(&mut shop), Err(Error::WriteUnknown(first)));
    shop.set_timeout(Duration::from_millis(100))?;
    let receipt = first.wait(&mut shop)?;
    assert_eq!(
        receipt,
        WriteReceipt {
            request: Request {
                owner: 0,
                sequence: 1
            },
            tag: Tag {
                counter: 1,
                writer: 0
            }
        }
    );
    assert_eq!(first.wait(&mut shop)?, receipt);
    assert_eq!(shop.read(1)?, "Steve");

    shop.crash(0)?;
    shop.restart(0)?;
    let second = shop.write(0, "Shirley")?;
    assert_eq!(second.request.sequence, 2);
    assert_eq!(second.tag.counter, 2);
    assert_eq!(first.wait(&mut shop), Err(Error::Invalid));
    Ok(())
}

#[test]
fn even_group_needs_a_third_door() -> Result<(), Error> {
    let mut shop = Simulation::seeded(4, 42, Writers::One(3), String::from("Moon"))?;
    shop.crash(0)?;
    shop.crash(1)?;
    let Err(Error::ReadTimeout(read)) = shop.read(2) else {
        panic!("two of four doors answered");
    };
    assert_eq!(shop.begin_read(2), Err(Error::Busy));

    shop.restart(1)?;
    assert_eq!(
        read.wait(&mut shop)?,
        ReadResult {
            request: Request {
                owner: 2,
                sequence: 1
            },
            tag: Tag::INITIAL,
            value: String::from("Moon")
        }
    );
    assert_eq!(shop.read(2)?, "Moon");
    assert_eq!(read.wait(&mut shop), Err(Error::Invalid));
    Ok(())
}

#[test]
fn repeat_the_c_and_python_races() -> Result<(), Error> {
    for (seed, a, b, name) in [
        (0, 2, 1, "Steve"),
        (1, 1, 1, "Shirley"),
        (6, 1, 2, "Shirley"),
    ] {
        let mut shop = Simulation::seeded(3, seed, Writers::All, String::from("Moon"))?;
        let ada = shop.begin_write(0, "Steve")?;
        let bo = shop.begin_write(1, "Shirley")?;
        let left = ada.wait(&mut shop)?;
        let right = bo.wait(&mut shop)?;
        assert_eq!(left.tag.counter, a);
        assert_eq!(right.tag.counter, b);

        let answer = shop.read_with_tag(2)?;
        assert_eq!(answer.value, name);
        assert_eq!(answer.tag, if a > b { left.tag } else { right.tag });
    }
    Ok(())
}

#[test]
fn each_call_belongs_to_one_shop() -> Result<(), Error> {
    let mut left = Simulation::seeded(1, 0, Writers::All, 0_i64)?;
    let mut right = Simulation::seeded(1, 0, Writers::All, 0_i64)?;
    let ada = left.begin_write(0, i64::MIN)?;
    let bo = right.begin_write(0, i64::MAX)?;
    assert_ne!(ada, bo);
    assert_eq!(ada.wait(&mut right), Err(Error::Invalid));
    assert_eq!(bo.wait(&mut left), Err(Error::Invalid));
    assert_eq!(ada.wait(&mut left)?.request.sequence, 1);
    assert_eq!(left.read(0)?, i64::MIN);

    drop(left);
    assert_eq!(bo.wait(&mut right)?.request.sequence, 1);
    assert_eq!(right.read(0)?, i64::MAX);
    Ok(())
}

#[test]
fn read_owns_the_bytes_across_a_restart() -> Result<(), Error> {
    let mut shop = Simulation::seeded(64, 42, Writers::One(63), Vec::<u8>::new())?;
    let full = [0, 255].repeat(32_768);
    assert_eq!(shop.write(63, vec![0; 65_537]), Err(Error::ValueTooLarge));
    assert_eq!(shop.write(63, full.as_slice())?.request.sequence, 1);
    let answer = shop.read_with_tag(0)?;
    assert_eq!(answer.tag.writer, 63);

    shop.crash(63)?;
    shop.restart(63)?;
    shop.write(63, Vec::new())?;
    assert_eq!(shop.read(1)?, b"");
    drop(shop);
    assert_eq!(answer.value, full);
    Ok(())
}

#[test]
fn check_inputs_before_admission() -> Result<(), Error> {
    for count in [0, 65, u64::MAX] {
        assert!(matches!(
            Simulation::seeded(count, 42, Writers::All, 0_i64),
            Err(Error::Invalid)
        ));
    }
    for peer in [3, u64::MAX] {
        assert!(matches!(
            Simulation::new(Writers::One(peer), 0_i64),
            Err(Error::Invalid)
        ));
    }
    assert!(matches!(
        Simulation::new(Writers::All, vec![0_u8; 65_537]),
        Err(Error::ValueTooLarge)
    ));

    let mut shop = Simulation::seeded(1, u64::MAX, Writers::All, 0_i64)?;
    for wait in [
        Duration::ZERO,
        Duration::from_micros(1_500),
        Duration::from_millis(60_001),
        Duration::MAX,
    ] {
        assert_eq!(shop.set_timeout(wait), Err(Error::InvalidTimeout));
    }

    shop.set_timeout(Duration::from_secs(60))?;
    assert_eq!(shop.read(1), Err(Error::Invalid));
    assert_eq!(shop.restart(0), Err(Error::Invalid));
    shop.crash(0)?;
    assert_eq!(shop.crash(0), Err(Error::Invalid));
    assert_eq!(shop.write(0, 5), Err(Error::Invalid));
    shop.restart(0)?;
    assert_eq!(shop.read_with_tag(0)?.request.sequence, 1);
    Ok(())
}

#[derive(Debug, PartialEq)]
struct Name(u8);

impl Codec for Name {
    fn encode(self) -> Vec<u8> {
        vec![self.0]
    }

    fn decode(bytes: &[u8]) -> Option<Self> {
        match bytes {
            [0] => None,
            [n] => Some(Self(*n)),
            _ => None,
        }
    }
}

#[test]
fn a_failed_decoder_leaves_the_register_running() -> Result<(), Error> {
    let mut shop = Simulation::new(Writers::One(0), Name(0))?;
    assert_eq!(shop.read(1), Err(Error::Decode));
    shop.write(0, Name(1))?;
    assert_eq!(shop.read(1)?, Name(1));
    Ok(())
}
