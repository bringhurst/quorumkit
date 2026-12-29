//! Can a fresh write steal an old receipt? Run the C power cuts through
//! the safe Rust calls. Only a wait on the original number can finish it.

use quorumkit::Codec;
use quorumkit::abd::{Error, ReadResult, Request, Simulation, Tag, WriteReceipt, Writers};
use std::time::Duration;

#[test]
fn a_read_carries_steve_to_another_majority() -> Result<(), Error> {
    let mut boards = Simulation::new(Writers::One(0), String::from("Gale"))?;
    boards.crash(1)?;
    boards.crash(2)?;

    let Err(Error::WriteUnknown(alice)) = boards.write(0, "Steve") else {
        panic!("one door cannot issue a receipt");
    };
    assert_eq!(boards.write(0, "Shirley"), Err(Error::Busy));

    boards.crash(0)?;
    boards.restart(0)?;
    assert_eq!(alice.wait(&mut boards), Err(Error::Invalid));
    boards.restart(1)?;
    assert_eq!(boards.write(1, "Shirley"), Err(Error::NotWriter));
    assert_eq!(boards.read(1)?, "Steve");

    boards.crash(0)?;
    boards.restart(2)?;
    assert_eq!(boards.read(2)?, "Steve");
    Ok(())
}

#[test]
fn wait_again_for_the_same_receipt() -> Result<(), Error> {
    let mut boards = Simulation::new(Writers::One(0), String::from("Gale"))?;
    boards.crash(1)?;
    boards.crash(2)?;
    let first = boards.begin_write(0, "Steve")?;
    assert_eq!(first.wait(&mut boards), Err(Error::WriteUnknown(first)));

    boards.restart(1)?;
    boards.set_timeout(Duration::from_millis(1))?;
    assert_eq!(first.wait(&mut boards), Err(Error::WriteUnknown(first)));
    boards.set_timeout(Duration::from_millis(100))?;
    let receipt = first.wait(&mut boards)?;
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
    assert_eq!(first.wait(&mut boards)?, receipt);
    assert_eq!(boards.read(1)?, "Steve");

    boards.crash(0)?;
    boards.restart(0)?;
    let second = boards.write(0, "Shirley")?;
    assert_eq!(second.request.sequence, 2);
    assert_eq!(second.tag.counter, 2);
    assert_eq!(first.wait(&mut boards), Err(Error::Invalid));
    Ok(())
}

#[test]
fn even_group_needs_a_third_door() -> Result<(), Error> {
    let mut boards = Simulation::seeded(4, 42, Writers::One(3), String::from("Gale"))?;
    boards.crash(0)?;
    boards.crash(1)?;
    let Err(Error::ReadTimeout(read)) = boards.read(2) else {
        panic!("two of four doors answered");
    };
    assert_eq!(boards.begin_read(2), Err(Error::Busy));

    boards.restart(1)?;
    assert_eq!(
        read.wait(&mut boards)?,
        ReadResult {
            request: Request {
                owner: 2,
                sequence: 1
            },
            tag: Tag::INITIAL,
            value: String::from("Gale")
        }
    );
    assert_eq!(boards.read(2)?, "Gale");
    assert_eq!(read.wait(&mut boards), Err(Error::Invalid));
    Ok(())
}

#[test]
fn repeat_the_c_and_python_races() -> Result<(), Error> {
    for (seed, a, b, name) in [
        (0, 2, 1, "Steve"),
        (1, 1, 1, "Shirley"),
        (6, 1, 2, "Shirley"),
    ] {
        let mut boards = Simulation::seeded(3, seed, Writers::All, String::from("Gale"))?;
        let alice = boards.begin_write(0, "Steve")?;
        let bob = boards.begin_write(1, "Shirley")?;
        let left = alice.wait(&mut boards)?;
        let right = bob.wait(&mut boards)?;
        assert_eq!(left.tag.counter, a);
        assert_eq!(right.tag.counter, b);

        let answer = boards.read_with_tag(2)?;
        assert_eq!(answer.value, name);
        assert_eq!(answer.tag, if a > b { left.tag } else { right.tag });
    }
    Ok(())
}

#[test]
fn each_call_belongs_to_one_boards() -> Result<(), Error> {
    let mut left = Simulation::seeded(1, 0, Writers::All, 0_i64)?;
    let mut right = Simulation::seeded(1, 0, Writers::All, 0_i64)?;
    let alice = left.begin_write(0, i64::MIN)?;
    let bob = right.begin_write(0, i64::MAX)?;
    assert_ne!(alice, bob);
    assert_eq!(alice.wait(&mut right), Err(Error::Invalid));
    assert_eq!(bob.wait(&mut left), Err(Error::Invalid));
    assert_eq!(alice.wait(&mut left)?.request.sequence, 1);
    assert_eq!(left.read(0)?, i64::MIN);

    drop(left);
    assert_eq!(bob.wait(&mut right)?.request.sequence, 1);
    assert_eq!(right.read(0)?, i64::MAX);
    Ok(())
}

#[test]
fn read_owns_the_bytes_across_a_restart() -> Result<(), Error> {
    let mut boards = Simulation::seeded(64, 42, Writers::One(63), Vec::<u8>::new())?;
    let full = [0, 255].repeat(32_768);
    assert_eq!(boards.write(63, vec![0; 65_537]), Err(Error::ValueTooLarge));
    assert_eq!(boards.write(63, full.as_slice())?.request.sequence, 1);
    let answer = boards.read_with_tag(0)?;
    assert_eq!(answer.tag.writer, 63);

    boards.crash(63)?;
    boards.restart(63)?;
    boards.write(63, Vec::new())?;
    assert_eq!(boards.read(1)?, b"");
    drop(boards);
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

    let mut boards = Simulation::seeded(1, u64::MAX, Writers::All, 0_i64)?;
    for wait in [
        Duration::ZERO,
        Duration::from_micros(1_500),
        Duration::from_millis(60_001),
        Duration::MAX,
    ] {
        assert_eq!(boards.set_timeout(wait), Err(Error::InvalidTimeout));
    }

    boards.set_timeout(Duration::from_secs(60))?;
    assert_eq!(boards.read(1), Err(Error::Invalid));
    assert_eq!(boards.restart(0), Err(Error::Invalid));
    boards.crash(0)?;
    assert_eq!(boards.crash(0), Err(Error::Invalid));
    assert_eq!(boards.write(0, 5), Err(Error::Invalid));
    boards.restart(0)?;
    assert_eq!(boards.read_with_tag(0)?.request.sequence, 1);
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
    let mut boards = Simulation::new(Writers::One(0), Name(0))?;
    assert_eq!(boards.read(1), Err(Error::Decode));
    boards.write(0, Name(1))?;
    assert_eq!(boards.read(1)?, Name(1));
    Ok(())
}
