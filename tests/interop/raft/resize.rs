//! Can a new learner recover Steve and see Shirley with the other four?

use quorumkit::raft::{
    CommitPosition, Entry, LogPosition, Membership, Peer, PeerError, StateMachine,
};
use std::error::Error;
use std::path::Path;
use std::time::{Duration, Instant};
use std::{env, io};

const WAIT: Duration = Duration::from_millis(50);

#[derive(Default)]
struct Edits(Vec<String>);

impl StateMachine for Edits {
    const SNAPSHOT_FORMAT: Option<&'static str> = Some("names/1");

    fn apply(&mut self, entry: Entry<'_>) -> io::Result<()> {
        let name = std::str::from_utf8(entry.data).map_err(io::Error::other)?;
        self.0.push(name.to_owned());
        Ok(())
    }

    fn snapshot(&self) -> io::Result<Vec<u8>> {
        Ok(self.0.concat().into_bytes())
    }

    fn restore(&mut self, image: Entry<'_>) -> io::Result<()> {
        assert!(self.0.is_empty());
        assert_eq!(image.position.index, 20);

        let text = std::str::from_utf8(image.data).map_err(io::Error::other)?;
        self.0.push(text.to_owned());
        Ok(())
    }
}

fn membership(peer: &mut Peer<Edits>, term: u64) -> Result<Membership, PeerError> {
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

fn change(peer: &mut Peer<Edits>, term: u64, edit: Edit, names: &[&str]) -> Result<(), PeerError> {
    for name in names {
        let approved = membership(peer, term)?;
        let change = match edit {
            Edit::Add => peer.add_voter(Instant::now(), name, &approved)?,
            Edit::Remove => peer.remove_voter(Instant::now(), name, &approved)?,
        };

        loop {
            if let Some(reply) = peer.check_change(change)? {
                let position = reply.position;
                println!("{} {} {}", reply.group, position.term, position.index);
                break;
            }

            peer.step(WAIT)?;
        }

        // The original approval for E leaves D out.
        if matches!(edit, Edit::Add) && *name == "d" {
            assert!(matches!(
                peer.add_voter(Instant::now(), "e", &approved),
                Err(PeerError::StaleMembership)
            ));
            println!("stale abc");
        }
    }

    Ok(())
}

fn main() -> Result<(), Box<dyn Error>> {
    let args: Vec<_> = env::args().collect();
    let [_, phase, local, log, keys, running, last @ ..] = args.as_slice() else {
        return Err("expected phase, peer, log, keys and run file".into());
    };

    let reopen = matches!(phase.as_str(), "reopen" | "snapshot" | "restore");
    let leader = local == "a";
    let edits = Edits::default();
    let now = Instant::now();
    let mut peer = if reopen {
        Peer::reopen("registry", local, log, edits, now)?
    } else if leader {
        Peer::create("registry", local, log, &["a"], edits, now)?
    } else {
        Peer::join_as_learner("registry", local, log, edits, now)?
    };

    peer.connect(keys, Duration::from_millis(500))?;
    if reopen {
        let [group, term, index, ..] = last else {
            return Err("expected group, term and index".into());
        };
        let committed = CommitPosition {
            group: group.clone(),
            position: LogPosition {
                term: term.parse()?,
                index: index.parse()?,
            },
        };

        loop {
            if let Some(state) = peer.read_at_least(&committed)? {
                println!("{}", state.0.concat());
                if phase == "restore" {
                    return Ok(());
                }
                break;
            }
            peer.step(WAIT)?;
        }
    }

    let mut term = 0;
    if leader {
        while !peer.status()?.leader_ready {
            peer.step(WAIT)?;
        }

        term = peer.status()?.term;
        if reopen {
            let disk = last.get(3).ok_or("expected B's directory")?;
            membership(&mut peer, term)?.retire("b", disk)?;

            if phase == "snapshot" {
                peer.snapshot(Instant::now())?;
            }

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
