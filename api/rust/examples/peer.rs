//! Can all three cashiers see Steve?

mod shop_pipes;

use quorumkit::raft::{Entry, Peer, StateMachine};
use shop_pipes::Pipes;
use std::error::Error;
use std::time::Instant;
use std::{env, io};

struct Sign {
    name: String,
}

impl StateMachine for Sign {
    fn apply(&mut self, order: Entry<'_>) -> io::Result<()> {
        self.name = String::from_utf8(order.data.to_vec()).map_err(io::Error::other)?;
        Ok(())
    }
}

fn main() -> Result<(), Box<dyn Error>> {
    let mut args = env::args().skip(1);
    let local = args.next().ok_or("missing voter name")?;
    let directory = args.next().ok_or("missing directory")?;

    let voters = ["a", "b", "c"];
    let sign = Sign {
        name: String::from("Moon"),
    };
    let mut peer = Peer::create("moon", &local, directory, &voters, sign, Instant::now())?;
    let mut pipes = Pipes::new(&local)?;
    let mut proposed = false;

    while peer.state()?.name == "Moon" {
        let status = peer.status()?;
        if status.leader_ready && !proposed {
            peer.propose(Instant::now(), status.term, b"Steve")?;
            proposed = true;
        }

        pipes.step(&mut peer)?;
    }

    let name = peer.state()?.name.clone();
    pipes.report(&mut peer, &name)
}
