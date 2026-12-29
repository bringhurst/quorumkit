//! Which name did Alice replace on file 1042?

use quorumkit::raft::{Error, Simulation};
use std::mem;

fn main() -> Result<(), Error> {
    let mut registry = Simulation::seeded(1, 42, String::from("Dave"), mem::replace)?;
    let mut leader = registry.wait_for_leader()?;

    let reply = leader.submit("Steve")?;
    println!("Before: {}", reply.result);
    println!("After: {}", leader.read_with_quorum()?);
    Ok(())
}
