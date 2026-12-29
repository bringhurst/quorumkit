//! Can the Registry recover a fee after a crash? Run three voters
//! with [`raft::Simulation`] or read a sign with [`abd::Simulation`].
//! Enable `swim` to probe the printer on your own event loop.
//! Link the native SDK from the same checkout.

pub mod abd;
mod bytes;
pub mod history;
pub mod raft;
pub mod sharding;

#[cfg(feature = "swim")]
pub mod swim;

use std::time::Duration;

/// How should a second door read Steve? Give every peer the same codec.
/// Each encoded value or command can take up to 65,536 bytes. Give the
/// same bytes the same meaning on replay.
pub trait Codec: Sized {
    /// Encode one value.
    fn encode(self) -> Vec<u8>;

    /// Recover the original value or return `None` for invalid bytes.
    fn decode(bytes: &[u8]) -> Option<Self>;
}

impl Codec for i64 {
    fn encode(self) -> Vec<u8> {
        self.to_be_bytes().to_vec()
    }

    fn decode(bytes: &[u8]) -> Option<Self> {
        Some(Self::from_be_bytes(bytes.try_into().ok()?))
    }
}

impl Codec for String {
    fn encode(self) -> Vec<u8> {
        self.into_bytes()
    }

    fn decode(bytes: &[u8]) -> Option<Self> {
        std::str::from_utf8(bytes).ok().map(str::to_owned)
    }
}

impl Codec for Vec<u8> {
    fn encode(self) -> Vec<u8> {
        self
    }

    fn decode(bytes: &[u8]) -> Option<Self> {
        Some(bytes.to_vec())
    }
}

// Both simulators take whole milliseconds on the virtual clock.
fn milliseconds(timeout: Duration) -> Option<u64> {
    let ms = u64::try_from(timeout.as_millis()).ok()?;
    if !(1..=60_000).contains(&ms) || timeout != Duration::from_millis(ms) {
        return None;
    }

    Some(ms)
}
