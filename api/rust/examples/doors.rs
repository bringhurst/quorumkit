//! Ada lost her receipt. Can Bo still read Steve?

use quorumkit::abd::{Error, Simulation, Writers};
use std::time::Duration;

fn main() -> Result<(), Error> {
    let mut shop = Simulation::new(Writers::One(0), String::from("Moon"))?;
    shop.set_timeout(Duration::from_millis(100))?;
    shop.crash(1)?;
    shop.crash(2)?;

    match shop.write(0, "Steve") {
        Err(Error::WriteUnknown(_)) => println!("Ada got no receipt"),
        Err(error) => return Err(error),
        Ok(_) => println!("Ada got a receipt"),
    }

    shop.crash(0)?;
    shop.restart(0)?;
    shop.restart(1)?;
    println!("Bo: {}", shop.read(1)?);

    shop.crash(0)?;
    shop.restart(2)?;
    println!("Charlie: {}", shop.read(2)?);
    Ok(())
}
