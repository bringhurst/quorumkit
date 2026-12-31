//! Will the restarted voter count Alice twice? Repeat the crash in C and Python
//! with a fee book that adds each payment to the previous balance.

use quorumkit::Codec;
use quorumkit::raft::{Error, Simulation};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::time::Duration;

fn collect(total: &mut i64, fee: i64) -> i64 {
    *total += fee;
    *total
}

fn payments(seed: u64) -> Result<(u64, u64, u64), Error> {
    let mut group = Simulation::seeded(3, seed, 0, collect)?;
    group.set_timeout(Duration::from_millis(1))?;
    assert!(matches!(group.wait_for_leader(), Err(Error::TimedOut)));

    group.set_timeout(Duration::from_secs(10))?;
    let mut leader = group.wait_for_leader()?;
    let first = leader.number();
    let alice = leader.submit(3)?;
    assert_eq!(alice.result, 3);
    assert_eq!(*leader.read_with_quorum()?, 3);

    let stopped = leader.crash()?;
    assert!(matches!(group.voter(first), Err(Error::Invalid)));

    let mut replacement = group.wait_for_leader()?;
    let second = replacement.number();
    assert_ne!(first, second);
    assert_eq!(*replacement.read_with_quorum()?, 3);

    let bob = replacement.submit(2)?;
    assert_eq!(bob.result, 5);
    assert!(bob.position.term() > alice.position.term());
    assert!(bob.position.index() > alice.position.index());

    let mut voter = group.restart(&stopped)?;
    assert_eq!(voter.number(), first);
    assert_eq!(*voter.read_at_least(bob.position)?, 5);
    assert_eq!(*voter.read_at_least(alice.position)?, 5);
    assert!(matches!(group.restart(&stopped), Err(Error::Invalid)));

    Ok((first, second, bob.position.index()))
}

#[test]
fn repeat_election_and_replay() -> Result<(), Error> {
    for seed in [0, 1, 42, u64::MAX] {
        assert_eq!(payments(seed)?, payments(seed)?);
    }

    Ok(())
}

#[test]
fn catch_up_from_a_snapshot_then_reopen() -> Result<(), Error> {
    let mut group = Simulation::new(0, collect)?;
    let leader = group.wait_for_leader()?.number();
    let offline = group.voter((leader + 1) % 3)?.crash()?;
    let mut desk = group.voter(leader)?;
    let first = desk.submit(7)?;
    desk.save_snapshot()?;
    assert_eq!(desk.save_snapshot(), Err(Error::Invalid));
    let second = desk.submit(2)?;

    let mut back = group.restart(&offline)?;
    assert_eq!(*back.read_at_least(second.position)?, 9);
    let stopped = back.crash()?;
    let mut reopened = group.restart(&stopped)?;
    assert_eq!(*reopened.read_at_least(first.position)?, 7);
    assert_eq!(*reopened.read_at_least(second.position)?, 9);
    reopened.save_snapshot()?;
    let stopped = reopened.crash()?;
    assert_eq!(*group.restart(&stopped)?.read_at_least(first.position)?, 9);
    Ok(())
}

#[test]
fn stop_when_the_book_cannot_be_decoded() -> Result<(), Error> {
    #[derive(Clone)]
    struct Book;
    impl Codec for Book {
        fn encode(self) -> Vec<u8> {
            vec![7]
        }
        fn decode(_: &[u8]) -> Option<Self> {
            None
        }
    }

    let mut group = Simulation::new(Book, |_: &mut Book, _: i64| ())?;
    let mut leader = group.wait_for_leader()?;
    leader.submit(7)?;
    leader.save_snapshot()?;
    let stopped = leader.crash()?;
    assert!(matches!(group.restart(&stopped), Err(Error::Decode)));
    assert!(matches!(group.wait_for_leader(), Err(Error::Stopped)));
    Ok(())
}

#[test]
fn a_payment_can_outlive_its_deadline() -> Result<(), Error> {
    let mut group = Simulation::new(0, collect)?;
    let mut leader = group.wait_for_leader()?;
    leader.set_timeout(Duration::from_millis(1))?;
    assert_eq!(leader.submit(3), Err(Error::OutcomeUnknown));
    assert!(group.packets_in_flight()? > 0);

    let mut voter = group.wait_for_leader()?;
    let bob = voter.submit(2)?;
    assert_eq!(bob.result, 5);
    assert_eq!(*voter.read_with_quorum()?, 5);
    Ok(())
}

#[test]
fn refusal_after_losing_both_followers() -> Result<(), Error> {
    let mut group = Simulation::seeded(3, 17, 0, collect)?;
    let first = group.wait_for_leader()?.number();
    for number in 0..3 {
        if number != first {
            let mut follower = group.voter(number)?;
            assert_eq!(follower.submit(2), Err(Error::NotLeader));
            follower.crash()?;
        }
    }

    let mut leader = group.voter(first)?;
    leader.set_timeout(Duration::from_millis(100))?;
    assert_eq!(leader.read_with_quorum(), Err(Error::TimedOut));
    assert_eq!(leader.submit(3), Err(Error::OutcomeUnknown));

    leader.set_timeout(Duration::from_secs(10))?;
    assert_eq!(leader.read_with_quorum(), Err(Error::NotLeader));
    assert_eq!(leader.submit(2), Err(Error::NotLeader));
    assert!(matches!(group.wait_for_leader(), Err(Error::TimedOut)));
    Ok(())
}

#[test]
fn keep_positions_and_disks_with_their_group() -> Result<(), Error> {
    let mut left = Simulation::seeded(1, 42, 0, collect)?;
    let mut right = Simulation::seeded(1, 42, 0, collect)?;
    let mut leader = left.wait_for_leader()?;
    let alice = leader.submit(3)?;
    let stopped = leader.crash()?;

    let mut voter = right.wait_for_leader()?;
    let bob = voter.submit(2)?;
    assert_ne!(alice.position, bob.position);
    assert_eq!(voter.read_at_least(alice.position), Err(Error::Invalid));

    let restart = voter.crash()?;
    assert!(matches!(right.restart(&stopped), Err(Error::Invalid)));
    assert!(matches!(left.restart(&restart), Err(Error::Invalid)));
    drop(left);

    let mut voter = right.restart(&restart)?;
    assert_eq!(*voter.read_at_least(bob.position)?, 2);
    assert_eq!(voter.submit(5)?.result, 7);
    Ok(())
}

#[test]
fn keep_the_previous_name_on_the_receipt() -> Result<(), Error> {
    let mut group = Simulation::new(String::from("Dave"), std::mem::replace)?;
    let mut leader = group.wait_for_leader()?;
    let alice = leader.submit("Steve\0🪿")?;
    let stopped = leader.crash()?;
    assert_eq!(alice.result, "Dave");

    let mut replacement = group.wait_for_leader()?;
    assert_eq!(replacement.read_with_quorum()?, "Steve\0🪿");
    let bob = replacement.submit("Shirley")?;
    assert_eq!(bob.result, "Steve\0🪿");
    assert_eq!(
        group.restart(&stopped)?.read_at_least(bob.position)?,
        "Shirley"
    );
    Ok(())
}

#[test]
fn binary_limits() -> Result<(), Error> {
    let mut group = Simulation::new(Vec::<u8>::new(), std::mem::replace)?;
    let mut leader = group.wait_for_leader()?;
    let full = [0, 255].repeat(32_768);
    assert_eq!(leader.submit(vec![0; 65_537]), Err(Error::CommandTooLarge));
    assert_eq!(leader.submit(full.as_slice())?.result, b"");
    assert_eq!(leader.submit(Vec::new())?.result, full);
    assert_eq!(leader.read_with_quorum()?, b"");
    Ok(())
}

#[test]
fn check_limits_before_advancing_time() -> Result<(), Error> {
    for count in [0, 65, u64::MAX] {
        assert!(matches!(
            Simulation::seeded(count, 0, 0, collect),
            Err(Error::Invalid)
        ));
    }

    let mut group = Simulation::seeded(64, 42, 0, collect)?;
    for wait in [
        Duration::ZERO,
        Duration::from_micros(1_500),
        Duration::from_millis(60_001),
        Duration::MAX,
    ] {
        assert_eq!(group.set_timeout(wait), Err(Error::InvalidTimeout));
    }

    group.set_timeout(Duration::from_secs(60))?;
    let mut leader = group.wait_for_leader()?;
    assert_eq!(
        leader.set_timeout(Duration::ZERO),
        Err(Error::InvalidTimeout)
    );
    let alice = leader.submit(i64::MAX)?;
    assert_eq!(*group.voter(63)?.read_at_least(alice.position)?, i64::MAX);
    assert!(matches!(group.voter(64), Err(Error::Invalid)));
    Ok(())
}

struct Unreadable;

impl Codec for Unreadable {
    fn encode(self) -> Vec<u8> {
        vec![255]
    }

    fn decode(_: &[u8]) -> Option<Self> {
        None
    }
}

#[test]
fn a_bad_command_stops_all_voters() -> Result<(), Error> {
    let mut group = Simulation::new((), |_, _: Unreadable| panic!("decoded bad bytes"))?;
    let mut leader = group.wait_for_leader()?;
    assert!(matches!(leader.submit(Unreadable), Err(Error::Decode)));
    assert_eq!(leader.read_with_quorum(), Err(Error::Stopped));
    assert!(matches!(group.voter(0), Err(Error::Stopped)));
    Ok(())
}

#[test]
fn panic_during_application_closes_the_group() -> Result<(), Error> {
    let mut group = Simulation::new(0, |total, fee: i64| {
        *total += fee;
        panic!("fee book full");
    })?;

    let mut leader = group.wait_for_leader()?;
    let failure = catch_unwind(AssertUnwindSafe(|| leader.submit(3)));
    assert!(failure.is_err());
    assert_eq!(leader.read_with_quorum(), Err(Error::Stopped));
    assert!(matches!(group.wait_for_leader(), Err(Error::Stopped)));
    Ok(())
}
