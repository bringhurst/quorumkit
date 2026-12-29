//! Can a new learner recover Steve and see Shirley with the other four?

use quorumkit::raft::{Entry, Membership, Peer, PeerError, StateMachine};
use std::error::Error;
use std::path::Path;
use std::time::{Duration, Instant};
use std::{env, io};

const WAIT: Duration = Duration::from_millis(50);

#[derive(Default)]
struct Sales(Vec<String>);

impl StateMachine for Sales {
    fn apply(&mut self, order: Entry<'_>) -> io::Result<()> {
        let name = std::str::from_utf8(order.data).map_err(io::Error::other)?;
        self.0.push(name.to_owned());
        Ok(())
    }
}

fn membership(peer: &mut Peer<Sales>, term: u64) -> Result<Membership, PeerError> {
    let read = peer.read_membership(Instant::now(), term)?;
    loop {
        if let Some(view) = peer.check_membership(read)? {
            assert!(view.is_stable());
            println!(
                "{} {} {} {} {}",
                view.group,
                view.term,
                view.configuration_index,
                view.applied,
                view.voters.concat()
            );
            return Ok(view);
        }

        peer.step(WAIT)?;
    }
}

enum Edit {
    Add,
    Remove,
}

fn change(peer: &mut Peer<Sales>, term: u64, edit: Edit, names: &[&str]) -> Result<(), PeerError> {
    for name in names {
        let approved = membership(peer, term)?;
        let change = match edit {
            Edit::Add => peer.add_voter(Instant::now(), name, &approved)?,
            Edit::Remove => peer.remove_voter(Instant::now(), name, &approved)?,
        };

        loop {
            if let Some(receipt) = peer.check_change(change)? {
                let position = receipt.position;
                println!("{} {} {}", receipt.group, position.term, position.index);
                break;
            }

            peer.step(WAIT)?;
        }
    }
    Ok(())
}

fn main() -> Result<(), Box<dyn Error>> {
    let args: Vec<_> = env::args().collect();
    let [_, phase, local, log, keys, running] = args.as_slice() else {
        return Err("expected phase, peer, log, keys and run file".into());
    };

    let reopen = phase == "reopen";
    let leader = local == "a";
    let sales = Sales::default();
    let now = Instant::now();
    let mut peer = if reopen {
        Peer::reopen("registry", local, log, sales, now)?
    } else if leader {
        Peer::create("registry", local, log, &["a"], sales, now)?
    } else {
        Peer::join_as_learner("registry", local, log, sales, now)?
    };

    peer.connect(keys, Duration::from_millis(500))?;

    let mut term = 0;
    if leader {
        while !peer.status()?.leader_ready {
            peer.step(WAIT)?;
        }

        term = peer.status()?.term;
        if reopen {
            membership(&mut peer, term)?;
            peer.propose(Instant::now(), term, b"Gus")?;
        } else {
            peer.propose(Instant::now(), term, b"Steve")?;
            change(&mut peer, term, Edit::Add, &["b", "c", "d", "e"])?;
            peer.propose(Instant::now(), term, b"Shirley")?;
        }
    }

    let expected = if reopen { 3 } else { 2 };
    while peer.state()?.0.len() < expected {
        peer.step(WAIT)?;
    }

    println!("{}", peer.state()?.0.concat());
    if reopen {
        return Ok(());
    }

    let marker = Path::new(if leader { phase } else { running });
    while marker.try_exists()? {
        peer.step(WAIT)?;
    }

    if leader {
        change(&mut peer, term, Edit::Remove, &["e", "d", "c", "b"])?;
        membership(&mut peer, term)?;
    }
    Ok(())
}
