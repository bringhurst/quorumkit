//! Will the restarted voter count Ada twice? Repeat the C and Python sales
//! with a till that adds each order to the previous balance.

use quorumkit::Codec;
use quorumkit::raft::{Error, Simulation};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::time::Duration;

fn sell(total: &mut i64, price: i64) -> i64 {
    *total += price;
    *total
}

fn sales(seed: u64) -> Result<(u64, u64, u64), Error> {
    let mut shop = Simulation::seeded(3, seed, 0, sell)?;
    shop.set_timeout(Duration::from_millis(1))?;
    assert!(matches!(shop.wait_for_leader(), Err(Error::TimedOut)));

    shop.set_timeout(Duration::from_secs(10))?;
    let mut leader = shop.wait_for_leader()?;
    let first = leader.number();
    let ada = leader.submit(3)?;
    assert_eq!(ada.result, 3);
    assert_eq!(*leader.read_with_quorum()?, 3);

    let stopped = leader.crash()?;
    assert!(matches!(shop.voter(first), Err(Error::Invalid)));

    let mut replacement = shop.wait_for_leader()?;
    let second = replacement.number();
    assert_ne!(first, second);
    assert_eq!(*replacement.read_with_quorum()?, 3);

    let bo = replacement.submit(2)?;
    assert_eq!(bo.result, 5);
    assert!(bo.position.term() > ada.position.term());
    assert!(bo.position.index() > ada.position.index());

    let mut cashier = shop.restart(&stopped)?;
    assert_eq!(cashier.number(), first);
    assert_eq!(*cashier.read_at_least(bo.position)?, 5);
    assert_eq!(*cashier.read_at_least(ada.position)?, 5);
    assert!(matches!(shop.restart(&stopped), Err(Error::Invalid)));

    Ok((first, second, bo.position.index()))
}

#[test]
fn repeat_election_and_replay() -> Result<(), Error> {
    for seed in [0, 1, 42, u64::MAX] {
        assert_eq!(sales(seed)?, sales(seed)?);
    }

    Ok(())
}

#[test]
fn one_millisecond_can_lose_the_receipt() -> Result<(), Error> {
    let mut shop = Simulation::new(0, sell)?;
    let mut leader = shop.wait_for_leader()?;
    leader.set_timeout(Duration::from_millis(1))?;
    assert_eq!(leader.submit(3), Err(Error::OutcomeUnknown));

    let mut cashier = shop.wait_for_leader()?;
    let bo = cashier.submit(2)?;
    assert_eq!(bo.result, 5);
    assert_eq!(*cashier.read_with_quorum()?, 5);
    Ok(())
}

#[test]
fn refusal_after_losing_both_followers() -> Result<(), Error> {
    let mut shop = Simulation::seeded(3, 17, 0, sell)?;
    let first = shop.wait_for_leader()?.number();
    for number in 0..3 {
        if number != first {
            let mut follower = shop.voter(number)?;
            assert_eq!(follower.submit(2), Err(Error::NotLeader));
            follower.crash()?;
        }
    }

    let mut leader = shop.voter(first)?;
    leader.set_timeout(Duration::from_millis(100))?;
    assert_eq!(leader.read_with_quorum(), Err(Error::TimedOut));
    assert_eq!(leader.submit(3), Err(Error::OutcomeUnknown));

    leader.set_timeout(Duration::from_secs(10))?;
    assert_eq!(leader.read_with_quorum(), Err(Error::NotLeader));
    assert_eq!(leader.submit(2), Err(Error::NotLeader));
    assert!(matches!(shop.wait_for_leader(), Err(Error::TimedOut)));
    Ok(())
}

#[test]
fn keep_positions_and_disks_with_their_shop() -> Result<(), Error> {
    let mut left = Simulation::seeded(1, 42, 0, sell)?;
    let mut right = Simulation::seeded(1, 42, 0, sell)?;
    let mut leader = left.wait_for_leader()?;
    let ada = leader.submit(3)?;
    let stopped = leader.crash()?;

    let mut cashier = right.wait_for_leader()?;
    let bo = cashier.submit(2)?;
    assert_ne!(ada.position, bo.position);
    assert_eq!(cashier.read_at_least(ada.position), Err(Error::Invalid));

    let restart = cashier.crash()?;
    assert!(matches!(right.restart(&stopped), Err(Error::Invalid)));
    assert!(matches!(left.restart(&restart), Err(Error::Invalid)));
    drop(left);

    let mut cashier = right.restart(&restart)?;
    assert_eq!(*cashier.read_at_least(bo.position)?, 2);
    assert_eq!(cashier.submit(5)?.result, 7);
    Ok(())
}

#[test]
fn keep_the_previous_name_on_the_receipt() -> Result<(), Error> {
    let mut shop = Simulation::new(String::from("Moon"), std::mem::replace)?;
    let mut leader = shop.wait_for_leader()?;
    let ada = leader.submit("Steve\0🌕")?;
    let stopped = leader.crash()?;
    assert_eq!(ada.result, "Moon");

    let mut replacement = shop.wait_for_leader()?;
    assert_eq!(replacement.read_with_quorum()?, "Steve\0🌕");
    let bo = replacement.submit("Shirley")?;
    assert_eq!(bo.result, "Steve\0🌕");
    assert_eq!(
        shop.restart(&stopped)?.read_at_least(bo.position)?,
        "Shirley"
    );
    Ok(())
}

#[test]
fn binary_limits() -> Result<(), Error> {
    let mut shop = Simulation::new(Vec::<u8>::new(), std::mem::replace)?;
    let mut leader = shop.wait_for_leader()?;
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
            Simulation::seeded(count, 0, 0, sell),
            Err(Error::Invalid)
        ));
    }

    let mut shop = Simulation::seeded(64, 42, 0, sell)?;
    for wait in [
        Duration::ZERO,
        Duration::from_micros(1_500),
        Duration::from_millis(60_001),
        Duration::MAX,
    ] {
        assert_eq!(shop.set_timeout(wait), Err(Error::InvalidTimeout));
    }

    shop.set_timeout(Duration::from_secs(60))?;
    let mut leader = shop.wait_for_leader()?;
    assert_eq!(
        leader.set_timeout(Duration::ZERO),
        Err(Error::InvalidTimeout)
    );
    let ada = leader.submit(i64::MAX)?;
    assert_eq!(*shop.voter(63)?.read_at_least(ada.position)?, i64::MAX);
    assert!(matches!(shop.voter(64), Err(Error::Invalid)));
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
fn a_bad_order_stops_all_voters() -> Result<(), Error> {
    let mut shop = Simulation::new((), |_, _: Unreadable| panic!("decoded bad bytes"))?;
    let mut leader = shop.wait_for_leader()?;
    assert!(matches!(leader.submit(Unreadable), Err(Error::Decode)));
    assert_eq!(leader.read_with_quorum(), Err(Error::Stopped));
    assert!(matches!(shop.voter(0), Err(Error::Stopped)));
    Ok(())
}

#[test]
fn panic_during_application_closes_the_group() -> Result<(), Error> {
    let mut shop = Simulation::new(0, |total, price: i64| {
        *total += price;
        panic!("cash drawer stuck");
    })?;

    let mut leader = shop.wait_for_leader()?;
    let failure = catch_unwind(AssertUnwindSafe(|| leader.submit(3)));
    assert!(failure.is_err());
    assert_eq!(leader.read_with_quorum(), Err(Error::Stopped));
    assert!(matches!(shop.wait_for_leader(), Err(Error::Stopped)));
    Ok(())
}
