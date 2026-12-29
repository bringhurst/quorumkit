//! Could the registry survive another outage while moving C's vote to D?

use quorumkit::raft::{Error, Voters};

#[test]
fn c_is_down_while_d_joins() -> Result<(), Error> {
    let three = ["a", "b", "c"];
    let four = ["a", "b", "c", "d"];
    let up = ["a", "b", "d"];

    for joint in [Voters::joint(&three, &four)?, Voters::joint(&four, &up)?] {
        assert!(joint.can_lose(&up, 0));
        assert!(!joint.can_lose(&up, 1));
        assert!(joint.can_lose(&four, 1));
    }

    assert!(Voters::stable(&up)?.can_lose(&up, 1));
    Ok(())
}

#[test]
fn only_one_name_appears_on_both_lists() -> Result<(), Error> {
    let mut before = ["Aa", "b", "鵝"].map(String::from);
    let mut after = ["鵝", "BB", "d"].map(String::from);
    let joint = Voters::joint(&before, &after)?;
    before[0].clear();
    after[1].clear();

    assert!(!joint.can_lose(&["鵝", "Aa", "Aa", "other"], 0));
    assert!(!joint.can_lose(&["鵝", "BB", "BB", "other"], 0));
    assert!(joint.can_lose(&["鵝", "Aa", "BB"], 0));
    assert!(!joint.can_lose(&["鵝", "Aa", "BB"], 1));
    assert!(joint.can_lose(&["b", "BB", "d", "Aa"], 0));
    Ok(())
}

#[test]
fn two_full_lists() -> Result<(), Error> {
    let both: Vec<_> = (0..1024).map(|i| i.to_string()).collect();
    let joint = Voters::joint(&both[..512], &both[512..])?;

    assert!(joint.can_lose(&both, 255));
    assert!(!joint.can_lose(&both, 256));
    assert!(!joint.can_lose(&both[1..], 255));
    assert!(!joint.can_lose(&both[..1023], 255));
    Ok(())
}

#[test]
fn one_voter_and_loss_limits() -> Result<(), Error> {
    let up = ["鵝".repeat(85) + "a"];
    let one = Voters::stable(&up)?;

    assert!(one.can_lose(&up, 0));
    assert!(!one.can_lose(&up[..0], 0));
    assert!(!one.can_lose(&up, u64::MAX));
    Ok(())
}

#[test]
fn reject_invalid_lists_before_counting() {
    let long = "鵝".repeat(86);
    let large: Vec<_> = (0..513).map(|i| i.to_string()).collect();
    let names: Vec<_> = large.iter().map(String::as_str).collect();

    for bad in [&[][..], &["a", "a"], &[""], &["a\0"], &[&long], &names] {
        assert!(matches!(Voters::stable(bad), Err(Error::Invalid)));
        assert!(matches!(Voters::joint(bad, &["a"]), Err(Error::Invalid)));
        assert!(matches!(Voters::joint(&["a"], bad), Err(Error::Invalid)));
    }
}
