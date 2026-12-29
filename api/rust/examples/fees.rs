//! The front desk lost power after Alice paid $3. Will it count Bob's $2?

use quorumkit::raft::{Error, Simulation};

fn collect(total: &mut i64, fee: i64) -> String {
    // Every voter runs this rule, including on replay. Print only in the caller.
    *total += fee;
    format!("Paid ${fee}")
}

fn main() -> Result<(), Error> {
    let mut book = Simulation::new(0, collect)?;
    let mut leader = book.wait_for_leader()?;
    let alice = leader.submit(3)?;
    println!("{}", alice.result);
    println!("Total: {}", leader.read_with_quorum()?);

    let stopped = leader.crash()?;
    let mut replacement = book.wait_for_leader()?;
    println!("After the election: {}", replacement.read_with_quorum()?);

    let bob = replacement.submit(2)?;
    let mut desk = book.restart(&stopped)?;
    println!("After replay: {}", desk.read_at_least(bob.position)?);

    // Alice's position sets a minimum. It cannot rewind the fee book.
    let total = desk.read_at_least(alice.position)?;
    println!("With Alice's receipt: {total}");
    Ok(())
}
