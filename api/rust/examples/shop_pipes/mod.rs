//! What wakes a voter when the pipe is quiet? Let one thread read frames
//! from cluster.py. Wait for a frame or the next deadline on the thread
//! that owns the voter. Only the launcher can write to our input pipe.

use quorumkit::raft::{Peer, StateMachine, Ticket};
use std::collections::HashMap;
use std::error::Error;
use std::io::{self, Read, Write};
use std::sync::mpsc::{self, Receiver, RecvTimeoutError};
use std::thread;
use std::time::Instant;

const LIMIT: usize = 1024 * 1024;

fn seat(name: &str) -> io::Result<u8> {
    match name.as_bytes() {
        [id @ b'a'..=b'c'] => Ok(*id),
        _ => Err(io::Error::other("unknown voter")),
    }
}

fn send(kind: u8, peer: u8, number: u64, data: &[u8]) -> io::Result<()> {
    if data.len() > LIMIT {
        return Err(io::Error::other("packet too large"));
    }

    let mut output = io::stdout().lock();
    output.write_all(&[kind, peer])?;
    output.write_all(&number.to_be_bytes())?;
    output.write_all(&(data.len() as u32).to_be_bytes())?;
    output.write_all(data)?;
    output.flush()
}

struct Frame {
    kind: u8,
    sender: String,
    number: u64,
    data: Vec<u8>,
}

fn read(input: &mut impl Read) -> io::Result<Option<Frame>> {
    let mut header = [0; 14];
    input.read_exact(&mut header)?;
    let [kind, sender, ..] = header;
    let number = u64::from_be_bytes(header[2..10].try_into().unwrap());
    let size = u32::from_be_bytes(header[10..14].try_into().unwrap()) as usize;

    if (kind, sender, number, size) == (b'S', b'-', 0, 0) {
        return Ok(None);
    }

    if !matches!(kind, b'Q' | b'R')
        || !(b'a'..=b'c').contains(&sender)
        || number == 0
        || size > LIMIT
    {
        return Err(io::Error::other("invalid frame"));
    }

    let mut data = vec![0; size];
    input.read_exact(&mut data)?;
    Ok(Some(Frame {
        kind,
        sender: char::from(sender).to_string(),
        number,
        data,
    }))
}

pub struct Pipes {
    local: u8,
    frames: Receiver<io::Result<Option<Frame>>>,
    pending: HashMap<u64, Ticket>,
}

impl Pipes {
    pub fn new(local: &str) -> io::Result<Self> {
        let local = seat(local)?;
        let (tx, frames) = mpsc::sync_channel(1);

        thread::spawn(move || {
            let mut input = io::stdin().lock();
            loop {
                let frame = read(&mut input);
                let finished = !matches!(frame, Ok(Some(_)));
                if tx.send(frame).is_err() || finished {
                    break;
                }
            }
        });

        Ok(Self {
            local,
            frames,
            pending: HashMap::new(),
        })
    }

    fn serve(&mut self, peer: &mut Peer<impl StateMachine>) -> Result<bool, Box<dyn Error>> {
        for request in peer.take_requests()? {
            let number = request.ticket.number();
            self.pending.insert(number, request.ticket);
            send(b'Q', seat(&request.destination)?, number, &request.data)?;
        }

        let wait = peer
            .status()?
            .deadline
            .saturating_duration_since(Instant::now());
        if wait.is_zero() {
            peer.tick(Instant::now())?;
            return Ok(true);
        }

        let frame = match self.frames.recv_timeout(wait) {
            Ok(frame) => frame?,
            Err(RecvTimeoutError::Timeout) => {
                peer.tick(Instant::now())?;
                return Ok(true);
            }
            Err(error) => return Err(error.into()),
        };

        let Some(frame) = frame else { return Ok(false) };

        let now = Instant::now();
        if frame.kind == b'Q' {
            let reply = peer.receive(now, &frame.sender, &frame.data)?;
            send(b'R', seat(&frame.sender)?, frame.number, &reply)?;
        } else {
            let ticket = self.pending.remove(&frame.number).ok_or("unknown call")?;
            peer.complete(now, &frame.sender, ticket, &frame.data)?;
        }
        Ok(true)
    }

    pub fn step(&mut self, peer: &mut Peer<impl StateMachine>) -> Result<(), Box<dyn Error>> {
        if !self.serve(peer)? {
            return Err("launcher stopped before the sale".into());
        }
        Ok(())
    }

    // Keep serving the followers until the launcher has all three reports.
    pub fn report(
        mut self,
        peer: &mut Peer<impl StateMachine>,
        name: &str,
    ) -> Result<(), Box<dyn Error>> {
        send(b'D', self.local, 0, name.as_bytes())?;
        while self.serve(peer)? {}
        Ok(())
    }
}
