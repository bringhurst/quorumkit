//! C is down. When can the Registry afford to lose one more voter?

use quorumkit::raft::{Error, Voters};

fn main() -> Result<(), Error> {
    let three = ["a", "b", "c"];
    let four = ["a", "b", "c", "d"];
    let up = ["a", "b", "d"];

    let adding = Voters::joint(&three, &four)?;
    let removing = Voters::joint(&four, &up)?;

    println!("Adding D: {}", adding.can_lose(&up, 1));
    println!("Removing C: {}", removing.can_lose(&up, 1));
    println!("After removal: {}", Voters::stable(&up)?.can_lose(&up, 1));
    Ok(())
}
