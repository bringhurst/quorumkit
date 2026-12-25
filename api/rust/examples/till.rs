//! Ada pays $3. Will the next leader remember the sale?

use quorumkit::raft::{Error, Simulation};

fn sell(total: &mut i64, price: i64) -> String {
    *total += price;
    format!("Paid ${price}")
}

fn main() -> Result<(), Error> {
    let mut shop = Simulation::new(0, sell)?;
    let mut leader = shop.wait_for_leader()?;
    let ada = leader.submit(3)?;
    println!("{}", ada.result);
    println!("Total: {}", leader.read_with_quorum()?);

    let stopped = leader.crash()?;
    let mut replacement = shop.wait_for_leader()?;
    println!("After the election: {}", replacement.read_with_quorum()?);

    let bo = replacement.submit(2)?;
    let mut cashier = shop.restart(&stopped)?;
    println!("After replay: {}", cashier.read_at_least(bo.position)?);
    Ok(())
}
