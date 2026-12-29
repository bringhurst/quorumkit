//! Did both offices see the same correction on file 1042?
use quorumkit::history::{Error, Reading, Verdict, check_log};

fn main() -> Result<(), Error> {
    let north = Reading::new(7, 10, &[b"Dave", b"Steve"]);
    let compare = |south: Reading<'_>| -> Result<(), Error> {
        match check_log(north, south)? {
            Verdict::Agreement { length } => println!("Matching records: {length}"),
            Verdict::Conflict { offset, .. } => println!("Conflict at offset {offset}"),
            Verdict::MissingPrefix { length, .. } => println!("Missing records: {length}"),
        }
        Ok(())
    };

    compare(Reading::new(7, 20, &[b"Dave"]))?;
    compare(Reading::new(7, 20, &[b"Dave", b"Shirley"]))?;

    // Bob's first record now lives in the archive.
    let mut south = Reading::new(7, 20, &[b"Shirley"]);
    south.base = 1;
    compare(south)?;

    south.prior = &[b"Dave"];
    compare(south)
}
