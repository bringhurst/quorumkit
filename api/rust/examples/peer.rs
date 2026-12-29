//! When does each voter see the correction to Steve?

use quorumkit::raft::{Entry, Peer, StateMachine};
use std::error::Error;
use std::path::PathBuf;
use std::time::{Duration, Instant};
use std::{env, io};

struct Sign {
    name: String,
}

impl StateMachine for Sign {
    fn apply(&mut self, entry: Entry<'_>) -> io::Result<()> {
        // The driver lends us the bytes only for this call.
        self.name = String::from_utf8(entry.data.to_vec()).map_err(io::Error::other)?;
        Ok(())
    }
}

fn main() -> Result<(), Box<dyn Error>> {
    let mut args = env::args().skip(1);
    let local = args.next().ok_or("missing voter name")?;
    let directory = args.next().ok_or("missing directory")?;
    let keys = args.next().ok_or("missing TLS directory")?;
    let running = PathBuf::from(args.next().ok_or("missing run file")?);

    let voters = ["a", "b", "c"];
    let sign = Sign {
        name: String::from("Dave"),
    };

    let mut peer = Peer::create("registry", &local, directory, &voters, sign, Instant::now())?;
    peer.connect(keys, Duration::from_millis(500))?;

    let mut proposed = false;
    while peer.state()?.name == "Dave" {
        // A failed start can leave this voter waiting for a majority.
        if !running.try_exists()? {
            return Err("stopped before the rename".into());
        }

        let status = peer.status()?;
        if status.leader_ready && !proposed {
            peer.propose(Instant::now(), status.term, b"Steve")?;
            proposed = true;
        }

        peer.step(Duration::from_secs(1))?;
    }

    println!("{local}: {}", peer.state()?.name);

    // The other offices may still need this voter to learn the commit.
    while running.try_exists()? {
        peer.step(Duration::from_millis(50))?;
    }

    Ok(())
}
