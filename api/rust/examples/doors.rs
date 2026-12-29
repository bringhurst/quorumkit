//! Alice updates one inspection board. How can Carol read Steve without it?

use quorumkit::abd::{Error, Simulation, Writers};
use std::time::Duration;

fn main() -> Result<(), Error> {
    let mut boards = Simulation::new(Writers::One(0), String::from("Gale"))?;
    boards.set_timeout(Duration::from_millis(100))?;

    // Without a second board, Alice can save Steve only on her own disk.
    boards.crash(1)?;
    boards.crash(2)?;

    match boards.write(0, "Steve") {
        Err(Error::WriteUnknown(_)) => println!("Alice got no receipt"),
        Err(error) => return Err(error),
        Ok(_) => println!("Alice got a receipt"),
    }

    // The lights go out at the front desk. Only the disk remembers Steve.
    boards.crash(0)?;
    boards.restart(0)?;
    boards.restart(1)?;
    println!("Bob: {}", boards.read(1)?);

    // The front desk closes again. Carol has to ask Bob's desk for help.
    boards.crash(0)?;
    boards.restart(2)?;
    println!("Carol: {}", boards.read(2)?);
    Ok(())
}
