//! What was the Moon called before Steve?

use quorumkit::raft::{Error, Simulation};
use std::mem;

fn main() -> Result<(), Error> {
    let mut shop = Simulation::seeded(1, 42, String::from("Moon"), mem::replace)?;
    let mut leader = shop.wait_for_leader()?;

    let receipt = leader.submit("Steve")?;
    println!("Before: {}", receipt.result);
    println!("After: {}", leader.read_with_quorum()?);
    Ok(())
}
