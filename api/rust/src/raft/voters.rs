//! Can the remaining voters still commit edits when D joins?
//! Use one number per name across both lists. See Raft §6.

use super::{Error, NAME_BYTES, VOTER_COUNT};
use std::collections::{BTreeSet, HashMap};

/// A proposed Raft configuration. Each voter list needs a majority.
/// This calculation contacts no replica and grants no votes.
#[derive(Debug)]
pub struct Voters {
    ids: HashMap<String, u64>,
    voters: Vec<u64>,
    old_voters: Vec<u64>,
}

fn number(names: &[impl AsRef<str>], ids: &mut HashMap<String, u64>) -> Result<Vec<u64>, Error> {
    if !VOTER_COUNT.contains(&names.len()) {
        return Err(Error::Invalid);
    }

    let mut result = Vec::with_capacity(names.len());
    for name in names {
        let name = name.as_ref();
        if !NAME_BYTES.contains(&name.len()) || name.contains('\0') {
            return Err(Error::Invalid);
        }

        let next = ids.len() as u64;
        let id = *ids.entry(name.to_owned()).or_insert(next);
        if result.contains(&id) {
            return Err(Error::Invalid);
        }

        result.push(id);
    }

    Ok(result)
}

impl Voters {
    /// Copy a list of 1 to 512 distinct names. Each name needs 1 to 256 UTF-8
    /// bytes without a zero byte. Invalid lists give [`Error::Invalid`].
    pub fn stable(voters: &[impl AsRef<str>]) -> Result<Self, Error> {
        let mut ids = HashMap::new();
        let voters = number(voters, &mut ids)?;

        Ok(Self {
            ids,
            voters,
            old_voters: Vec::new(),
        })
    }

    /// Try a joint change. Both lists must pass the checks in [`Self::stable`].
    /// A name on both lists counts once on each.
    pub fn joint(before: &[impl AsRef<str>], after: &[impl AsRef<str>]) -> Result<Self, Error> {
        let mut group = Self::stable(after)?;
        group.old_voters = number(before, &mut group.ids)?;
        Ok(group)
    }

    /// Will every list keep a majority after any `losses` more outages?
    /// Pass zero to check the voters on hand. Repeated names and outsiders
    /// have no effect. Assume the survivors can communicate and vote.
    /// False also covers failure to start the native runtime.
    pub fn can_lose(&self, available: &[impl AsRef<str>], losses: u64) -> bool {
        let up: BTreeSet<_> = available
            .iter()
            .filter_map(|name| self.ids.get(name.as_ref()).copied())
            .collect();
        let peers: Vec<_> = up.into_iter().collect();

        let group = Configuration {
            voters: self.voters.as_ptr(),
            count: self.voters.len(),
            old_voters: self.old_voters.as_ptr(),
            old_count: self.old_voters.len(),
        };

        // SAFETY: all three arrays live through the call. Each count comes
        // from the matching vector. The C rule borrows the arrays only here.
        unsafe { quorumkit_raft_can_lose(group, peers.as_ptr(), peers.len(), losses) }
    }
}

#[repr(C)]
struct Configuration {
    voters: *const u64,
    count: usize,
    old_voters: *const u64,
    old_count: usize,
}

#[link(name = "quorumkit_native")]
unsafe extern "C" {
    fn quorumkit_raft_can_lose(
        group: Configuration,
        available: *const u64,
        count: usize,
        losses: u64,
    ) -> bool;
}
