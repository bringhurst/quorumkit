//! Which name goes on Alice's receipt when she corrects file 1042?

use quorumkit::raft::{Error, Simulation};
use std::mem;

fn main() -> Result<(), Error> {
    let mut registry = Simulation::seeded(1, 42, String::from("Dave"), mem::replace)?;
    let mut leader = registry.wait_for_leader()?;

    let receipt = leader.submit("Steve")?;
    println!("Before: {}", receipt.result);
    println!("After: {}", leader.read_with_quorum()?);
    Ok(())
}
