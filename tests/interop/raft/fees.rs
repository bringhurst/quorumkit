//! Follow Alice's fee through an election and a replay of both payments.

use quorumkit::raft::{Error, Position, Simulation};
use std::time::Duration;

type Book = Simulation<i64, i64, i64>;

fn collect(total: &mut i64, fee: i64) -> i64 {
    println!("apply {total} {fee}");
    *total += fee;
    *total
}

fn wait_for_copies(book: &mut Book, at: Position, offline: Option<u64>) -> Result<(), Error> {
    for id in 0..3 {
        if Some(id) != offline {
            let mut voter = book.voter(id)?;
            println!("seen {id} {}", voter.read_at_least(at)?);
        }
    }
    Ok(())
}

fn main() -> Result<(), Error> {
    let mut book = Book::seeded(3, 42, 0, collect)?;
    book.set_timeout(Duration::from_millis(1))?;
    assert!(matches!(book.wait_for_leader(), Err(Error::TimedOut)));
    println!("leader timeout");

    book.set_timeout(Duration::from_secs(10))?;
    let mut first = book.wait_for_leader()?;
    let front = first.number();
    let alice = first.submit(3)?;
    let at = alice.position;
    println!("paid {front} {} {} {}", at.term(), at.index(), alice.result);
    wait_for_copies(&mut book, at, None)?;

    // A voter borrows the group. End the borrow to count the outstanding packets.
    let mut reader = book.voter(front)?;
    reader.set_timeout(Duration::from_millis(1))?;
    assert_eq!(reader.read_with_quorum(), Err(Error::TimedOut));
    println!("read timeout");

    let packets = book.packets_in_flight()?;
    let stopped = book.voter(front)?.crash()?;
    assert!(packets > 0 && packets == book.packets_in_flight()?);
    println!("crash {front} in flight {packets}");

    let mut next = book.wait_for_leader()?;
    let id = next.number();
    println!("read {id} {}", next.read_with_quorum()?);
    let bob = next.submit(2)?;
    let at = bob.position;
    println!("paid {id} {} {} {}", at.term(), at.index(), bob.result);
    wait_for_copies(&mut book, at, Some(front))?;

    let mut back = book.restart(&stopped)?;
    println!("restart {} {}", back.number(), back.read_at_least(at)?);
    Ok(())
}
